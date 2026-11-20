/* SPDX-License-Identifier: BSD-3-Clause */
/* Isolated L1 protocol checks; this fixture does not execute firmware. */
#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-migrate.h"
#include "sgi-launch.h"
#include "sgi-wait.h"
#include "sgi-l1-test.h"
#include "sgi-l1-identity-vectors.h"
#include "sgi-l1-chimera-env-vectors.h"
#include "sgi-test.h"
#include <poll.h>
#include <sys/socket.h>

static uint64_t l1_test_base = 0x11000000ULL;
#define BASE l1_test_base

static void expect_router_error(QTestState *s, uint8_t subchannel);
static void expect_raw_reply(QTestState *s, const uint8_t *expected,
                             size_t length);
static size_t general(QTestState *s, uint16_t code, const uint8_t *args,
                      size_t args_len, unsigned count, uint8_t *reply);
static void integer(uint8_t *out, uint32_t value);
static size_t eeprom_read(QTestState *s, unsigned component, unsigned area,
                          unsigned offset, unsigned length, uint8_t *reply);
static void assert_cpu_context_record(QTestState *s, uint32_t word,
                                      uint32_t cpu_mhz, uint32_t hub_mhz,
                                      const char *name, const char *part,
                                      const char *revision,
                                      uint8_t *reply, size_t reply_size);
#define PATH "/machine/peripheral/l1"
#define L1 "/machine/peripheral/l1c"
#define UART " -device sgi-l1-uart,id=l1,controller=l1c"
#define IROUTER_FRAGMENT_MAX 0x400

static QTestState *start(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -device sgi-l1,id=l1c"
                               UART " -S");
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    return s;
}

static uint16_t fcs(uint16_t v, uint8_t b)
{
    return sgi_l1_test_fcs(v, b);
}

static void put(QTestState *s, uint8_t b)
{
    sgi_l1_test_put(s, BASE, b);
}

static void send_frame(QTestState *s, const uint8_t *p, size_t n, bool corrupt)
{
    sgi_l1_test_send(s, BASE, p, n, corrupt);
}

static size_t receive(QTestState *s, uint8_t *p)
{
    return sgi_l1_test_receive(s, BASE, p, 131);
}

static void send_frame_at(QTestState *s, uint64_t base, const uint8_t *p,
                          size_t n)
{
    sgi_l1_test_send(s, base, p, n, false);
}

static size_t receive_at(QTestState *s, uint64_t base, uint8_t *p,
                         size_t capacity)
{
    return sgi_l1_test_receive(s, base, p, capacity);
}

static size_t irouter_brick_request(uint8_t *request)
{
    static const uint8_t captured[] = {
        0x10, 0, 0, 0, 0, 0x30, 1, 1, 0, 0x2b,
        0, 0x2b, 2, 0, 0, 0x81, 0, 0, 0x0f, 0xff,
        0xf0, 3, 0x2f, 0xff, 0xf0, 0, 2, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0x0a,
        1, 0, 7, 0, 0, 0, 0x34, 'b', 'r', 'i',
        'c', 'k', ' ', 0,
    };

    memcpy(request, captured, sizeof(captured));
    return sizeof(captured);
}

static QTestState *start_irouter(const char *l1_properties, bool second_uart,
                                 const char *extra)
{
    QTestState *s = qtest_initf(
        "-M none -cpu R10000 -S %s -device sgi-l1,id=l1c,%s "
        "-device sgi-l1-uart,id=l1,controller=l1c %s",
        extra, l1_properties,
        second_uart ? "-device sgi-l1-uart,id=l1b,controller=l1c,"
                    "transport-index=1" : "");

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    if (second_uart) {
        qtest_sysbus_mmio_map(s, "/machine/peripheral/l1b", 0, BASE + 0x1000);
    }
    return s;
}

static void test_uart(void)
{
    QTestState *s = start();
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    g_assert_cmphex(qtest_readq(s, BASE + 0x30), ==, 0x10);
    qtest_writeq(s, BASE + 0x18, 0x80);
    qtest_writeq(s, BASE, 13);
    qtest_writeq(s, BASE + 8, 0x42);
    g_assert_cmphex(qtest_readq(s, BASE), ==, 13);
    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 0x42);
    qtest_writeq(s, BASE + 0x18, 3);
    g_assert_cmphex(qtest_readq(s, BASE + 0x18), ==, 3);
    qtest_writeb(s, BASE + 0x1f, 0x80);
    g_assert_cmphex(qtest_readq(s, BASE + 0x18), ==, 3);
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 1);
    qtest_quit(s);
}

static void test_frames(void)
{
    QTestState *s = start();
    const uint8_t display[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 5,
                                1, 1, 'a', 0x7e, 0x7d, 0 };
    const uint8_t success[] = { 0x30, 0, 0, 0, 0, 0 };
    const uint8_t wire[] = { 0x7e, 0x30, 0, 0, 0, 0, 0, 0x5f, 0x30, 0x7e };
    uint8_t reply[131];
    g_autoptr(QDict) result = NULL;
    send_frame(s, display, sizeof(display), true);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    send_frame(s, display, sizeof(display), false);
    for (unsigned i = 0; i < sizeof(wire); i++) {
        g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
        g_assert_cmphex(qtest_readq(s, BASE), ==, wire[i]);
    }
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    result = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                         "{'path':%s,'property':'display-line-2'}}", L1);
    g_assert_cmpstr(qdict_get_str(result, "return"), ==, "a~}");
    qtest_writeq(s, BASE, 0x7e);
    for (unsigned i = 0; i < 150; i++) {
        qtest_writeq(s, BASE, 0x33);
    }
    qtest_writeq(s, BASE, 0x7e);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_writeq(s, BASE, 0x7e);
    qtest_writeq(s, BASE, 0x7d);
    qtest_writeq(s, BASE, 0x7e);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    send_frame(s, display, sizeof(display), false);
    send_frame(s, display, sizeof(display), false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(success));
    g_assert_cmpuint(receive(s, reply), ==, sizeof(success));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);
}

static void test_output_escape_startup(void)
{
    QTestState *s = qtest_init(
        "-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
        "\"id\":\"l1c\",\"brick-serial\":\"A\\r\\u0011\\u0013B\"}' "
        "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
        "\"controller\":\"l1c\"}'");
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 4, 0 };
    const uint8_t wire[] = {
        0x7e, 0x30, 0, 0, 0, 0, 1, 1, 'A',
        0x7d, 0x2d, 0x11, 0x13, 'B', 0, 0x42, 0x84, 0x7e
    };

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    send_frame(s, request, sizeof(request), false);
    expect_raw_reply(s, wire, sizeof(wire));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_system_reset(s);
    send_frame(s, request, sizeof(request), false);
    expect_raw_reply(s, wire, sizeof(wire));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);
}

static void test_identity(void)
{
    QTestState *s = start();
    uint8_t request[] = { 0x11, 0x0f, 0xff, 0xf0, 6, 0, 3, 0 };
    uint8_t expected[] = { 0x31, 0, 0, 0, 0, 2, 0, 0, 0, 0, 65,
                           0, 0, 0, 0, '4' };
    uint8_t reply[131];
    for (unsigned i = 0; i < 2; i++) {
        send_frame(s, request, sizeof(request) - i, false);
        g_assert_cmpuint(receive(s, reply), ==, sizeof(expected));
        g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
    }
    request[1] = 0x4f;
    send_frame(s, request, sizeof(request), false);
    expect_router_error(s, 17);
    qtest_quit(s);
}

static void test_errors(void)
{
    QTestState *s = start();
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0xab, 0xcd, 0 };
    uint8_t reply[131];
    const uint8_t unknown[] = { 0x30, 0xff, 0xff, 0xff, 0x9b, 0 };
    const uint8_t count[] = { 0x30, 0xff, 0xff, 0xff, 0x9c, 0 };
    send_frame(s, request, sizeof(request), false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(unknown));
    g_assert_cmpmem(reply, sizeof(unknown), unknown, sizeof(unknown));
    request[5] = 0x10;
    request[6] = 5;
    send_frame(s, request, sizeof(request), false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(count));
    g_assert_cmpmem(reply, sizeof(count), count, sizeof(count));
    qtest_quit(s);
}

static void test_irouter_brick_exact(void)
{
    static const uint8_t response_prefix[] = {
        0, 0x8b, 2, 0, 0, 0x81, 1, 0,
        0, 0x04, 0x42, 0x15, 0, 0x04, 0x40, 3, 2, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0x0a, 1, 0, 0x67, 0, 0, 0, 0x34,
    };
    static const char text[] =
        "rack: 001, slot: 04, partition: none, type: Chimera Server "
        "[?MB flash], serial:(null), source: OTHER\n\n";
    uint8_t inner[sizeof(response_prefix) + sizeof(text)];
    uint8_t first[1 + 9 + 113], continuation[1 + 9 + 26], reply[131];
    uint8_t request[53];
    size_t request_length = irouter_brick_request(request);
    QTestState *s = qtest_init(
        "-M none -cpu R10000 -S -device sgi-l1,id=l1c,rack=1,bay=4,"
        "partition=0,brick-type-code=55,irouter-compat=on "
        "-device sgi-l1-uart,id=l1,controller=l1c");

    g_assert_cmpuint(sizeof(text), ==, 103);
    g_assert_cmpuint(sizeof(inner), ==, 139);
    memcpy(inner, response_prefix, sizeof(response_prefix));
    memcpy(inner + sizeof(response_prefix), text, sizeof(text));
    first[0] = continuation[0] = 0x30;
    memset(first + 1, 0, 4);
    first[5] = 0x30;
    first[6] = 1;
    first[7] = 1;
    first[8] = 0;
    first[9] = sizeof(inner);
    memcpy(first + 10, inner, 113);
    memset(continuation + 1, 0, 4);
    continuation[5] = 0x30;
    continuation[6] = 3;
    continuation[7] = continuation[8] = continuation[9] = 0;
    memcpy(continuation + 10, inner + 113, 26);

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    send_frame(s, request, request_length, false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(first));
    g_assert_cmpmem(reply, sizeof(first), first, sizeof(first));
    g_assert_cmpuint(receive(s, reply), ==, sizeof(continuation));
    g_assert_cmpmem(reply, sizeof(continuation), continuation,
                    sizeof(continuation));
    qtest_quit(s);
}

static void irouter_send_chunk(QTestState *s, uint64_t base, uint8_t channel,
                               uint16_t command, uint8_t count,
                               uint16_t fragment_length,
                               const uint8_t *data, size_t data_length)
{
    uint8_t packet[10 + IROUTER_FRAGMENT_MAX] = { 0 };

    g_assert_cmpuint(data_length, <=, IROUTER_FRAGMENT_MAX);
    packet[0] = channel;
    stw_be_p(packet + 5, command);
    packet[7] = count;
    stw_be_p(packet + 8, fragment_length);
    memcpy(packet + 10, data, data_length);
    send_frame_at(s, base, packet, 10 + data_length);
}

static size_t irouter_encode_frame(const uint8_t *packet, size_t length,
                                   uint8_t *wire)
{
    uint16_t crc = 0xffff;
    size_t used = 0;

    wire[used++] = 0x7e;
    for (size_t i = 0; i < length; i++) {
        uint8_t byte = packet[i];

        crc = sgi_l1_test_fcs(crc, byte);
        if (byte == 0x7e || byte == 0x7d) {
            wire[used++] = 0x7d;
            byte ^= 0x20;
        }
        wire[used++] = byte;
    }
    crc = ~crc;
    for (unsigned i = 0; i < 2; i++) {
        uint8_t byte = i ? crc >> 8 : crc;

        if (byte == 0x7e || byte == 0x7d) {
            wire[used++] = 0x7d;
            byte ^= 0x20;
        }
        wire[used++] = byte;
    }
    wire[used++] = 0x7e;
    return used;
}

static size_t irouter_receive(QTestState *s, uint64_t base, uint8_t *channel,
                              uint8_t *inner, size_t capacity)
{
    uint8_t packet[131];
    size_t packet_length, total, expected;
    unsigned chunks = 0;

    packet_length = receive_at(s, base, packet, sizeof(packet));
    g_assert_cmpuint(packet_length, >=, 10);
    *channel = packet[0];
    g_assert_cmpmem(packet + 1, 4, "\0\0\0\0", 4);
    g_assert_cmphex(packet[5], ==, 0x30);
    g_assert_cmphex(packet[6], ==, 1);
    g_assert_cmphex(packet[7], ==, 1);
    expected = lduw_be_p(packet + 8);
    g_assert_cmpuint(expected, >, 0);
    g_assert_cmpuint(expected, <=, IROUTER_FRAGMENT_MAX);
    total = packet_length - 10;
    g_assert_cmpuint(total, <=, 113);
    g_assert_cmpuint(total, <=, expected);
    g_assert_cmpuint(total, <=, capacity);
    memcpy(inner, packet + 10, total);
    chunks++;

    while (total < lduw_be_p(inner)) {
        size_t bytes;

        g_assert_cmpuint(chunks, <, 10);
        packet_length = receive_at(s, base, packet, sizeof(packet));
        g_assert_cmpuint(packet_length, >=, 11);
        g_assert_cmphex(packet[0], ==, *channel);
        g_assert_cmpmem(packet + 1, 4, "\0\0\0\0", 4);
        g_assert_cmphex(packet[5], ==, 0x30);
        g_assert_cmphex(packet[6], ==, 3);
        g_assert_cmphex(packet[7], ==, 0);
        g_assert_cmphex(packet[8], ==, 0);
        g_assert_cmphex(packet[9], ==, 0);
        bytes = packet_length - 10;
        g_assert_cmpuint(bytes, <=, 113);
        g_assert_cmpuint(total + bytes, <=, capacity);
        memcpy(inner + total, packet + 10, bytes);
        total += bytes;
        chunks++;
    }
    g_assert_cmpuint(total, ==, lduw_be_p(inner));
    return total;
}

static void irouter_expect_default(QTestState *s, uint64_t base,
                                   uint8_t channel, uint32_t destination)
{
    uint8_t inner[IROUTER_FRAGMENT_MAX];
    uint8_t reply_channel;
    size_t length = irouter_receive(s, base, &reply_channel, inner,
                                    sizeof(inner));
    static const char expected[] =
        "rack: 001, slot: 04, partition: none, type: Chimera Server "
        "[?MB flash], serial:(null), source: OTHER\n\n";

    g_assert_cmphex(reply_channel, ==, channel);
    g_assert_cmpuint(length, ==, 139);
    g_assert_cmphex(inner[4], ==, 0);
    g_assert_cmpuint(ldl_be_p(inner + 8), ==, destination);
    g_assert_cmphex(ldl_be_p(inner + 12), ==, 0x00044003);
    g_assert_cmphex(inner[17], ==, 0);
    g_assert_cmpmem(inner + 36, sizeof(expected), expected, sizeof(expected));
}

static void irouter_expect_text(QTestState *s, uint64_t base,
                                uint8_t channel, uint32_t destination,
                                uint32_t source, const char *expected)
{
    uint8_t inner[IROUTER_FRAGMENT_MAX];
    uint8_t reply_channel;
    size_t length = irouter_receive(s, base, &reply_channel, inner,
                                    sizeof(inner));
    size_t text_length = strlen(expected) + 1;
    g_autofree char *actual = NULL;

    g_assert_cmphex(reply_channel, ==, channel);
    g_assert_cmpuint(length, ==, lduw_be_p(inner));
    g_assert_cmpuint(ldl_be_p(inner + 8), ==, destination);
    g_assert_cmpuint(ldl_be_p(inner + 12), ==, source);
    g_assert_cmpuint(length, >=, 36 + text_length);
    actual = g_strndup((const char *)inner + 36, length - 36);
    g_assert_cmpstr(actual, ==, expected);
    g_assert_cmpmem(inner + 36, text_length, expected, text_length);
}

static void irouter_expect_exact_brick_reply(QTestState *s, uint64_t base,
                                             uint32_t destination,
                                             uint32_t source,
                                             const char *text)
{
    uint8_t inner[IROUTER_FRAGMENT_MAX] = { 0 };
    uint8_t first[10 + 113] = { 0 };
    uint8_t continuation[10 + 113] = { 0 };
    uint8_t reply[131];
    size_t text_length = strlen(text) + 1;
    size_t inner_length = 36 + text_length;
    size_t first_data_length = MIN(inner_length, 113);
    size_t continuation_data_length = inner_length - first_data_length;

    g_assert_cmpuint(inner_length, <=, sizeof(inner));
    g_assert_cmpuint(continuation_data_length, >, 0);
    g_assert_cmpuint(continuation_data_length, <=, 113);
    stw_be_p(inner, inner_length);
    inner[2] = 2;
    inner[5] = 0x81;
    inner[6] = 1;
    stl_be_p(inner + 8, destination);
    stl_be_p(inner + 12, source);
    inner[16] = 2;
    inner[28] = 0x0a;
    inner[29] = 1;
    stw_be_p(inner + 30, text_length);
    stl_be_p(inner + 32, 0x34);
    memcpy(inner + 36, text, text_length);

    first[0] = continuation[0] = 0x30;
    first[5] = continuation[5] = 0x30;
    first[6] = 1;
    first[7] = 1;
    stw_be_p(first + 8, inner_length);
    continuation[6] = 3;
    memcpy(first + 10, inner, first_data_length);
    memcpy(continuation + 10, inner + first_data_length,
           continuation_data_length);

    g_assert_cmpuint(receive_at(s, base, reply, sizeof(reply)), ==,
                     10 + first_data_length);
    g_assert_cmpmem(reply, 10 + first_data_length, first,
                    10 + first_data_length);
    g_assert_cmpuint(receive_at(s, base, reply, sizeof(reply)), ==,
                     10 + continuation_data_length);
    g_assert_cmpmem(reply, 10 + continuation_data_length, continuation,
                    10 + continuation_data_length);
}

static void test_irouter_fragment_channel_transport(void)
{
    uint8_t request[53];
    uint8_t remainder[43];
    uint8_t wire[112];
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        true, "");

    g_assert_cmpuint(request_length, ==, 53);
    memcpy(remainder, request + 10, sizeof(remainder));
    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(remainder),
                       remainder, 12);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    request[0] = 0x11;
    send_frame_at(s, BASE, request, request_length);
    irouter_expect_default(s, BASE, 0x31, 0x00044235);
    request[0] = 0x10;
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    irouter_expect_default(s, BASE, 0x30, 0x00044215);

    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(remainder),
                       remainder, 12);
    send_frame_at(s, BASE + 0x1000, request, request_length);
    irouter_expect_default(s, BASE + 0x1000, 0x30, 0x00044615);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    irouter_expect_default(s, BASE, 0x30, 0x00044215);

    request[0] = 0x10;
    size_t wire_length = irouter_encode_frame(request, request_length, wire);
    g_assert_cmpuint(wire_length, >, 16);
    for (unsigned i = 0; i < 16; i++) {
        qtest_writeq(s, BASE, wire[i]);
    }
    request[0] = 0x11;
    send_frame_at(s, BASE + 0x1000, request, request_length);
    request[0] = 0x10;
    for (size_t i = 16; i < wire_length; i++) {
        qtest_writeq(s, BASE, wire[i]);
    }
    irouter_expect_default(s, BASE, 0x30, 0x00044215);
    irouter_expect_default(s, BASE + 0x1000, 0x31, 0x00044635);
    qtest_quit(s);
}

static void test_irouter_reset_and_negative(void)
{
    uint8_t request[53];
    uint8_t remainder[43];
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");

    memcpy(remainder, request + 10, sizeof(remainder));
    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(remainder),
                       remainder, 12);
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    send_frame_at(s, BASE, request, request_length);
    irouter_expect_default(s, BASE, 0x30, 0x00044215);
    qtest_quit(s);

    s = start();
    {
        g_autoptr(QDict) result = qtest_qmp(s,
            "{'execute':'qom-get','arguments':"
            "{'path':%s,'property':'irouter-compat'}}", L1);
        g_assert_false(qdict_get_bool(result, "return"));
    }
    send_frame_at(s, BASE, request, request_length);
    expect_router_error(s, 16);
    qtest_quit(s);

    s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");
    {
        const uint8_t short_wrapper[] = {
            0x10, 0, 0, 0, 0, 0x30, 1,
        };

        send_frame_at(s, BASE, short_wrapper, sizeof(short_wrapper));
        g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    }
    memcpy(remainder, request + 10, sizeof(remainder));
    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(remainder),
                       remainder, 12);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    send_frame_at(s, BASE, request, request_length);
    irouter_expect_default(s, BASE, 0x30, 0x00044215);
    qtest_quit(s);

    s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=52,irouter-compat=on",
        false, "");
    send_frame_at(s, BASE, request, request_length);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       remainder, sizeof(remainder));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);

    s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");
    request[46] = 'r';
    memcpy(request + 47, "eset\0", 5);
    send_frame_at(s, BASE, request, request_length);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);
}

static void test_irouter_replace_pending(void)
{
    GError *error = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *quoted_log = NULL, *extra = NULL;
    g_autofree char *log_contents = NULL;
    uint8_t old_request[53], new_request[53], old_fragment[43];
    size_t request_length;
    int fd = g_file_open_tmp("sn1-l1-irouter-replace-XXXXXX.log",
                             &log_path, &error);
    QTestState *s;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    quoted_log = g_shell_quote(log_path);
    extra = g_strdup_printf("-d guest_errors -D %s", quoted_log);
    request_length = irouter_brick_request(old_request);
    g_assert_cmpuint(irouter_brick_request(new_request), ==, request_length);
    old_request[14] = 0x12;
    old_request[27] = 0x34;
    memcpy(old_fragment, old_request + 10, sizeof(old_fragment));
    s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, extra);

    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(old_fragment),
                       old_fragment, 12);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    send_frame_at(s, BASE, new_request, request_length);
    irouter_expect_default(s, BASE, 0x30, 0x00044215);
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       old_fragment + 12, sizeof(old_fragment) - 12);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);

    g_assert_true(g_file_get_contents(log_path, &log_contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(log_contents,
                            "sgi-l1: replacing pending IRouter request"));
    g_assert_cmpint(unlink(log_path), ==, 0);
}

static void test_irouter_multifragment_refusal(void)
{
    uint8_t request[53];
    const uint8_t last_fragment[] = { 0xde, 0xad, 0xbe, 0xef };
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");

    g_assert_cmpuint(request_length, ==, sizeof(request));
    /* The extra fragment is synthetic; its descriptor mapping is unknown. */
    request[15] = 0x82;
    irouter_send_chunk(s, BASE, 0x10, 0x3001, 2, 43, request + 10, 43);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    irouter_send_chunk(s, BASE, 0x10, 0x3002, 0, sizeof(last_fragment),
                       last_fragment, sizeof(last_fragment));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    request[0] = 0x11;
    request[15] = 0x81;
    send_frame_at(s, BASE, request, request_length);
    irouter_expect_default(s, BASE, 0x31, 0x00044235);
    qtest_quit(s);
}

static void test_irouter_identity_overrides(void)
{
    uint8_t request[53];
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=2,bay=5,partition=3,brick-type-code=57,irouter-compat=on,"
        "brick-serial=SERIAL-X", false, "");
    static const char serial[] =
        "rack: 002, slot: 05, partition: 3, type: Chimera WS [?MB flash], "
        "serial:SERIAL-X, source: OTHER\n\n";

    send_frame_at(s, BASE, request, request_length);
    irouter_expect_text(s, BASE, 0x30, 0x00085215, 0x00085003, serial);
    qtest_quit(s);

    s = start_irouter(
        "rack=3,bay=2,partition=255,brick-type-code=81,irouter-compat=on,"
        "brick-serial=", false, "");
    /* A stored 255 is replaced by 0 at start-up (l1-brick-profiles.rst). */
    static const char empty_serial[] =
        "rack: 003, slot: 02, partition: none, type: Rackmount WS [?MB "
        "flash], serial:, source: OTHER\n\n";

    send_frame_at(s, BASE, request, request_length);
    irouter_expect_text(s, BASE, 0x30, 0x000c2215, 0x000c2003,
                        empty_serial);
    qtest_quit(s);
}

static void o300_expect_reply(QTestState *s, uint64_t base,
                              const uint8_t *request, uint8_t channel,
                              uint32_t destination, uint32_t source,
                              const char *text);

static void test_o300_irouter_brick(void)
{
    uint8_t request[53];
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=1,bay=1,partition=0,brick-type-code=52,"
        "o300-l1cmd-compat=on",
        false, "");
    static const char expected[] =
        "rack: 001, slot: 01, partition: none, type: C (IP45) "
        "[EMU-UNKNOWN flash], serial:EMU-UNKNOWN-BSN, "
        "source: EMULATED\n\n";

    send_frame_at(s, BASE, request, request_length);
    o300_expect_reply(s, BASE, request, 0x30, 0x00041215, 0x00041003,
                      expected);
    qtest_quit(s);
}

static size_t o300_irouter_request(uint8_t *request, const char *command)
{
    size_t length = strlen(command) + 1;

    g_assert_cmpuint(length, <=, 12);
    irouter_brick_request(request);
    stw_be_p(request + 8, 36 + length);
    stw_be_p(request + 10, 36 + length);
    stw_be_p(request + 40, length);
    memcpy(request + 46, command, length);
    return 46 + length;
}

static void o300_expect_reply(QTestState *s, uint64_t base,
                              const uint8_t *request, uint8_t channel,
                              uint32_t destination, uint32_t source,
                              const char *text)
{
    uint8_t actual[IROUTER_FRAGMENT_MAX];
    uint8_t expected[IROUTER_FRAGMENT_MAX] = { 0 };
    uint8_t reply_channel;
    size_t text_length = strlen(text) + 1;
    size_t length = 36 + text_length;

    g_assert_cmpuint(length, <=, sizeof(expected));
    stw_be_p(expected, length);
    expected[2] = 2;
    expected[4] = request[14];
    expected[5] = 0x81;
    expected[6] = 1;
    stl_be_p(expected + 8, destination);
    stl_be_p(expected + 12, source);
    expected[16] = 2;
    expected[17] = request[27];
    memcpy(expected + 18, request + 28, 2);
    expected[28] = 0x0a;
    expected[29] = 1;
    stw_be_p(expected + 30, text_length);
    stl_be_p(expected + 32, 0x34);
    memcpy(expected + 36, text, text_length);
    g_assert_cmpuint(irouter_receive(s, base, &reply_channel, actual,
                                     sizeof(actual)), ==, length);
    g_assert_cmphex(reply_channel, ==, channel);
    g_assert_cmpmem(actual, length, expected, length);
    g_assert_cmphex(qtest_readq(s, base + 0x28), ==, 0x60);
}

static void test_o300_irouter_version(void)
{
    uint8_t request[59];
    QTestState *s = start_irouter(
        "rack=1,bay=1,brick-type-code=52,"
        "o300-l1cmd-compat=on,"
        "revision-major=1,revision-minor=18,revision-patch=5",
        false, "");
    static const char expected[] =
        "L1 1.18.5 (Image EMU-UNKNOWN), Built EMU-UNKNOWN "
        "[EMU-ORIGIN300-L1]\n\n";

    send_frame_at(s, BASE, request, o300_irouter_request(request,
                                                         "version "));
    o300_expect_reply(s, BASE, request, 0x30, 0x00041215, 0x00041003,
                      expected);
    qtest_quit(s);
}

static void test_o300_irouter_serial_all(void)
{
    uint8_t request[59];
    QTestState *s = start_irouter(
        "rack=1,bay=1,brick-type-code=52,"
        "o300-l1cmd-compat=on,"
        "node-board-name=IP45_2CPU,node-board-part=030-1780-001,"
        "node-board-revision=-C,mac-record=io8-board,"
        "mac=02:00:00:00:00:01", false, "");
    static const char expected[] =
        "Data                            Location      Value\n"
        "------------------------------  ------------  --------\n"
        "Local System Serial Number      EMULATED      EMU-UNKNOWN-SSN\n"
        "Reference System Serial Number  EMULATED      EMU-UNKNOWN-REF-SSN\n"
        "Local Brick Serial Number       EMULATED      EMU-UNKNOWN-BSN\n"
        "Reference Brick Serial Number   EMULATED      EMU-UNKNOWN-REF-BSN\n"
        "\n"
        "EEPROM      Product Name    Serial        Part Number           Rev  T/W\n"
        "----------  --------------  -------------  --------------------  ---  ------\n"
        "NODE        IP45_2CPU       EMUN00        030-1780-001          -C   00\n"
        "IO8         IO8             EMUI00        NOTOBSERVED0          00   00\n"
        "\nAdditional EEPROM and DIMM inventory: EMU-UNKNOWN\n\n";

    send_frame_at(s, BASE, request, o300_irouter_request(request,
                                                         "serial all "));
    o300_expect_reply(s, BASE, request, 0x30, 0x00041215, 0x00041003,
                      expected);
    qtest_quit(s);
}

static void test_o300_irouter_overrides(void)
{
    uint8_t request[59];
    uint8_t inner[IROUTER_FRAGMENT_MAX], channel;
    size_t inner_length;
    QTestState *s = start_irouter(
        "rack=2,bay=5,partition=3,brick-type-code=52,"
        "o300-l1cmd-compat=on,brick-serial=BSN1,system-serial=SSN1,"
        "revision-major=2,revision-minor=3,revision-patch=4",
        false, "");
    static const char brick[] =
        "rack: 002, slot: 05, partition: 3, type: C (IP45) "
        "[EMU-UNKNOWN flash], serial:BSN1, source: CONFIGURED\n\n";
    static const char version[] =
        "L1 2.3.4 (Image EMU-UNKNOWN), Built EMU-UNKNOWN "
        "[EMU-ORIGIN300-L1]\n\n";

    o300_irouter_request(request, "brick ");
    request[0] = 0x12;
    request[14] = 0x47;
    request[22] = 0x12;
    request[23] = 0x34;
    request[24] = 0x56;
    request[25] = 0x78;
    request[27] = 0x16;
    request[28] = 0xab;
    request[29] = 0xcd;
    send_frame_at(s, BASE, request, 53);
    o300_expect_reply(s, BASE, request, 0x32, 0x00085255, 0x00085003,
                      brick);

    send_frame_at(s, BASE, request,
                  o300_irouter_request(request, "version "));
    o300_expect_reply(s, BASE, request, 0x30, 0x00085215, 0x00085003,
                      version);

    send_frame_at(s, BASE, request,
                  o300_irouter_request(request, "serial all "));
    inner_length = irouter_receive(s, BASE, &channel, inner, sizeof(inner));
    g_assert_cmphex(channel, ==, 0x30);
    g_assert_cmpuint(lduw_be_p(inner), ==, inner_length);
    g_assert_cmphex(inner[6], ==, 1);
    g_assert_nonnull(g_strstr_len((const char *)inner + 36,
                                  inner_length - 36,
        "Local System Serial Number      CONFIGURED    SSN1\n"));
    g_assert_nonnull(g_strstr_len((const char *)inner + 36,
                                  inner_length - 36,
        "Reference System Serial Number  EMULATED      EMU-UNKNOWN-REF-SSN\n"));
    g_assert_nonnull(g_strstr_len((const char *)inner + 36,
                                  inner_length - 36,
        "Local Brick Serial Number       CONFIGURED    BSN1\n"));
    g_assert_nonnull(g_strstr_len((const char *)inner + 36,
                                  inner_length - 36,
        "Reference Brick Serial Number   EMULATED      EMU-UNKNOWN-REF-BSN\n"));
    g_assert_nonnull(g_strstr_len((const char *)inner + 36,
                                  inner_length - 36,
        "EMU-UNKNOWN-NODE-PRODUCT"));
    g_assert_nonnull(g_strstr_len((const char *)inner + 36,
                                  inner_length - 36,
        "EMU-UNKNOWN-IO8-PRODUCT"));
    qtest_quit(s);
}

static void test_o300_irouter_selection(void)
{
    uint8_t request[59];
    QTestState *s;

    s = start_irouter("brick-type-code=52,irouter-compat=on", false, "");
    send_frame_at(s, BASE, request,
                  o300_irouter_request(request, "brick "));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);

    s = start_irouter("brick-type-code=37,"
                      "o300-l1cmd-compat=on", false, "");
    send_frame_at(s, BASE, request,
                  o300_irouter_request(request, "brick "));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);

    s = start_irouter("brick-type-code=52,"
                      "o300-l1cmd-compat=on", false, "");
    send_frame_at(s, BASE, request,
                  o300_irouter_request(request, "reset "));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);
}

static void test_o300_irouter_isolation_reset(void)
{
    uint8_t request[53], remainder[43];
    QTestState *s = start_irouter(
        "rack=1,bay=1,brick-type-code=52,"
        "o300-l1cmd-compat=on", true, "");
    static const char expected[] =
        "rack: 001, slot: 01, partition: none, type: C (IP45) "
        "[EMU-UNKNOWN flash], serial:EMU-UNKNOWN-BSN, "
        "source: EMULATED\n\n";

    irouter_brick_request(request);
    memcpy(remainder, request + 10, sizeof(remainder));
    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(remainder),
                       remainder, 12);
    request[0] = 0x11;
    send_frame_at(s, BASE + 0x1000, request, sizeof(request));
    o300_expect_reply(s, BASE + 0x1000, request, 0x31, 0x00041635,
                      0x00041003, expected);
    send_frame_at(s, BASE, request, sizeof(request));
    o300_expect_reply(s, BASE, request, 0x31, 0x00041235, 0x00041003,
                      expected);
    request[0] = 0x10;
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    o300_expect_reply(s, BASE, request, 0x30, 0x00041215, 0x00041003,
                      expected);

    irouter_send_chunk(s, BASE, 0x10, 0x3001, 1, sizeof(remainder),
                       remainder, 12);
    qtest_system_reset(s);
    irouter_send_chunk(s, BASE, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    qtest_quit(s);
}

static void test_o300_irouter_ordinary_requests(void)
{
    static const char *const profiles[] = {
        "brick-type-code=52,brick-serial=BSN1,"
        "node-board-name=IP45_2CPU,node-board-part=030-1780-001,"
        "node-board-revision=-C",
        "brick-type-code=52,o300-l1cmd-compat=on,"
        "brick-serial=BSN1,node-board-name=IP45_2CPU,"
        "node-board-part=030-1780-001,node-board-revision=-C",
    };
    QTestState *off = start_irouter(profiles[0], false, "");
    QTestState *on = start_irouter(profiles[1], false, "");
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 4, 0 };
    uint8_t off_reply[131], on_reply[131];
    size_t off_length, on_length;

    send_frame_at(off, BASE, request, sizeof(request));
    send_frame_at(on, BASE, request, sizeof(request));
    off_length = receive_at(off, BASE, off_reply, sizeof(off_reply));
    on_length = receive_at(on, BASE, on_reply, sizeof(on_reply));
    g_assert_cmpuint(on_length, ==, off_length);
    g_assert_cmpmem(on_reply, on_length, off_reply, off_length);

    off_length = eeprom_read(off, 0, 2, 0, 32, off_reply);
    on_length = eeprom_read(on, 0, 2, 0, 32, on_reply);
    g_assert_cmpuint(on_length, ==, off_length);
    g_assert_cmpmem(on_reply, on_length, off_reply, off_length);
    qtest_quit(on);
    qtest_quit(off);
}

static void test_o300_irouter_partial_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("o300-irouter-migration-XXXXXX",
                                          &error);
    g_autofree char *socket = NULL, *uri = NULL;
    uint8_t request[53], remainder[43];
    const char *profile = "rack=1,bay=1,brick-type-code=52,"
                          "o300-l1cmd-compat=on";
    static const char expected[] =
        "rack: 001, slot: 01, partition: none, type: C (IP45) "
        "[EMU-UNKNOWN flash], serial:EMU-UNKNOWN-BSN, "
        "source: EMULATED\n\n";
    QTestState *from, *to;

    g_assert_no_error(error);
    irouter_brick_request(request);
    memcpy(remainder, request + 10, sizeof(remainder));
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start_irouter(profile, true, "");
    to = start_irouter(profile, true, "-incoming defer");
    irouter_send_chunk(from, BASE + 0x1000, 0x10, 0x3001, 1,
                       sizeof(remainder), remainder, 12);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    irouter_send_chunk(to, BASE + 0x1000, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    o300_expect_reply(to, BASE + 0x1000, request, 0x30, 0x00041615,
                      0x00041003, expected);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_o300_irouter_raw_board_record(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("o300-irouter-board-XXXXXX",
                                          &error);
    g_autofree char *path = NULL;
    uint8_t board[sizeof(expected_node_board_2cpu)];
    uint8_t request[59];
    uint8_t sum = 0;
    QTestState *s;
    static const char expected[] =
        "Data                            Location      Value\n"
        "------------------------------  ------------  --------\n"
        "Local System Serial Number      EMULATED      EMU-UNKNOWN-SSN\n"
        "Reference System Serial Number  EMULATED      EMU-UNKNOWN-REF-SSN\n"
        "Local Brick Serial Number       EMULATED      EMU-UNKNOWN-BSN\n"
        "Reference Brick Serial Number   EMULATED      EMU-UNKNOWN-REF-BSN\n"
        "\n"
        "EEPROM      Product Name    Serial        Part Number           Rev  T/W\n"
        "----------  --------------  -------------  --------------------  ---  ------\n"
        "NODE        IP45_2CPU       ABC123        030-1780-001          -C   00\n"
        "IO8         IO8             EMUI00        NOTOBSERVED0          00   00\n"
        "\nAdditional EEPROM and DIMM inventory: EMU-UNKNOWN\n\n";

    g_assert_no_error(error);
    memcpy(board, expected_node_board_2cpu, sizeof(board));
    memcpy(board + 27, "ABC123", 6);
    for (unsigned i = 0; i < sizeof(board) - 1; i++) {
        sum += board[i];
    }
    board[sizeof(board) - 1] = -sum;
    path = g_build_filename(dir, "node-board.bin", NULL);
    g_assert_true(g_file_set_contents(path, (const char *)board,
                                      sizeof(board), &error));
    g_assert_no_error(error);
    s = qtest_initf(
        "-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
        "\"id\":\"l1c\",\"brick-type-code\":52,"
        "\"o300-l1cmd-compat\":true,"
        "\"node-board-name\":\"IP45_2CPU\","
        "\"node-board-part\":\"030-1780-001\","
        "\"node-board-revision\":\"-C\","
        "\"mac\":\"02:00:00:00:00:01\","
        "\"mac-record\":\"io8-board\","
        "\"board-eeprom\":[\"%s\",\"\"]}' "
        "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
        "\"controller\":\"l1c\"}'",
        path);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    send_frame_at(s, BASE, request,
                  o300_irouter_request(request, "serial all "));
    o300_expect_reply(s, BASE, request, 0x30, 0x00041215, 0x00041003,
                      expected);
    qtest_quit(s);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_irouter_plain_command(void)
{
    uint8_t request[53];
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");

    request[8] = 0;
    request[9] = 42;
    request[10] = 0;
    request[11] = 42;
    request[40] = 0;
    request[41] = 6;
    request[51] = 0;
    send_frame_at(s, BASE, request, request_length - 1);
    irouter_expect_default(s, BASE, 0x30, 0x00044215);
    qtest_quit(s);
}

static void test_irouter_sequence_preservation(void)
{
    uint8_t request[53], inner[IROUTER_FRAGMENT_MAX], channel;
    size_t request_length = irouter_brick_request(request);
    QTestState *s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");

    request[14] = 0x34;
    request[27] = 0x12;
    send_frame_at(s, BASE, request, request_length);
    g_assert_cmpuint(irouter_receive(s, BASE, &channel, inner,
                                     sizeof(inner)), ==, 139);
    g_assert_cmphex(channel, ==, 0x30);
    g_assert_cmphex(inner[4], ==, 0x34);
    g_assert_cmphex(inner[17], ==, 0x12);
    qtest_quit(s);
}

static void test_irouter_partial_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-irouter-migration-XXXXXX",
                                          &error);
    g_autofree char *socket = NULL, *uri = NULL;
    uint8_t request[53];
    uint8_t remainder[43];
    static const char migrated_text[] =
        "rack: 001, slot: 04, partition: none, type: Chimera Server "
        "[?MB flash], serial:SERIAL-X, source: OTHER\n\n";
    const char *profile = "rack=1,bay=4,partition=0,brick-type-code=55,"
                          "irouter-compat=on,brick-serial=SERIAL-X";
    QTestState *from, *to;

    g_assert_no_error(error);
    g_assert_cmpuint(irouter_brick_request(request), ==, sizeof(request));
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    memcpy(remainder, request + 10, sizeof(remainder));
    from = start_irouter(profile, true, "");
    to = start_irouter(profile, true, "-incoming defer");
    irouter_send_chunk(from, BASE + 0x1000, 0x10, 0x3001, 1,
                       sizeof(remainder), remainder, 12);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    irouter_send_chunk(to, BASE + 0x1000, 0x10, 0x3003, 0, 0,
                       remainder + 12, sizeof(remainder) - 12);
    irouter_expect_text(to, BASE + 0x1000, 0x30, 0x00044615, 0x00044003,
                        migrated_text);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);

    for (unsigned mismatch = 0; mismatch < 3; mismatch++) {
        g_autofree char *mismatch_dir = NULL;
        g_autofree char *mismatch_socket = NULL, *mismatch_uri = NULL;
        const char *destination = mismatch == 0 ?
            "rack=1,bay=4,partition=0,brick-type-code=55,"
            "irouter-compat=off,brick-serial=SERIAL-X" : mismatch == 1 ?
            "rack=1,bay=4,partition=0,brick-type-code=55,"
            "irouter-compat=on,brick-serial=SERIAL-Y" :
            "rack=1,bay=4,partition=0,brick-type-code=57,"
            "irouter-compat=on,brick-serial=SERIAL-X";

        mismatch_dir = g_dir_make_tmp("l1-irouter-mismatch-XXXXXX", &error);
        g_assert_no_error(error);
        mismatch_socket = g_build_filename(mismatch_dir, "migration.sock",
                                           NULL);
        mismatch_uri = g_strdup_printf("unix:%s", mismatch_socket);
        from = start_irouter(profile, false, "");
        to = start_irouter(destination, false, "-incoming defer");
        qtest_set_expected_status(to, EXIT_FAILURE);
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}",
            mismatch_uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", mismatch_uri);
        qtest_wait_qemu(to);
        qtest_quit(to);
        qtest_quit(from);
        unlink(mismatch_socket);
        g_assert_cmpint(rmdir(mismatch_dir), ==, 0);
    }
}

static void test_irouter_nonzero_destination_routing(void)
{
    QTestState *s = start_irouter(
        "rack=1,bay=4,partition=0,brick-type-code=55,irouter-compat=on",
        false, "");
    const uint8_t request[] = {
        0x10, 0x12, 0x34, 0x50, 0x06, 0x30, 0x01, 0,
    };

    send_frame_at(s, BASE, request, sizeof(request));
    expect_router_error(s, 16);
    qtest_quit(s);
}

static void test_reset(void)
{
    QTestState *s = start();
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    qtest_writeq(s, BASE + 0x18, 3);
    send_frame(s, request, sizeof(request), false);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    g_assert_cmphex(qtest_readq(s, BASE + 0x18), ==, 0);
    send_frame(s, request, sizeof(request), false);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
    qtest_quit(s);
}

static QTestState *start_files(const char *spd, const char *board,
                               const char *io8, const char *chassis,
                               const char *extra)
{
    QTestState *s = qtest_initf(
        "-M none -cpu R10000 -S %s -device '{\"driver\":\"sgi-l1\","
        "\"id\":\"l1c\",\"spd-eeprom\":[\"%s\"],"
        "\"board-eeprom\":[\"%s\",\"%s\"],"
        "\"chassis-eeprom\":[\"%s\"]}' "
        /* JSON devices are created after key=value ones; keep the order. */
        "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
        "\"controller\":\"l1c\"}'",
        extra, spd, board, io8, chassis);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    return s;
}

static QTestState *start_selected(const char *board, const char *spd,
                                  const char *extra)
{
    QTestState *s = qtest_initf(
        "-M none -cpu R10000 -S %s -device '{\"driver\":\"sgi-l1\","
        "\"id\":\"l1c\",\"board-record-eeprom\":[\"%s\"],"
        "\"spd-record-eeprom\":[\"\",\"\",\"%s\"]}' "
        "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
        "\"controller\":\"l1c\"}'",
        extra, board, spd);

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    return s;
}

static size_t eeprom_format(QTestState *s, uint32_t component,
                            uint8_t *reply)
{
    uint8_t arg[5];

    integer(arg, component);
    return general(s, 7, arg, sizeof(arg), 1, reply);
}

static void expect_format(QTestState *s, uint32_t component,
                          const uint32_t *values, unsigned count)
{
    uint8_t expected[51] = { 0x30, 0, 0, 0, 0 };
    uint8_t reply[131];

    expected[5] = count;
    for (unsigned i = 0; i < count; i++) {
        integer(expected + 6 + 5 * i, values[i]);
    }
    g_assert_cmpuint(eeprom_format(s, component, reply), ==, 6 + 5 * count);
    g_assert_cmpmem(reply, 6 + 5 * count, expected, 6 + 5 * count);
}

static size_t eeprom_read(QTestState *s, unsigned component, unsigned area,
                          unsigned offset, unsigned length, uint8_t *reply)
{
    uint8_t request[28] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 6, 4 };
    unsigned values[] = { component, area, offset, length };
    for (unsigned i = 0; i < 4; i++) {
        unsigned v = values[i];
        request[9 + 5 * i] = v >> 24;
        request[10 + 5 * i] = v >> 16;
        request[11 + 5 * i] = v >> 8;
        request[12 + 5 * i] = v;
    }
    send_frame(s, request, sizeof(request), false);
    return receive(s, reply);
}

static void test_eeprom(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-eeprom-XXXXXX", &error);
    g_autofree char *spd_path = NULL;
    g_autofree char *board_path = NULL;
    uint8_t spd[128] = { 0 }, board[17], reply[131];
    QTestState *s;
    g_assert_no_error(error);
    spd_path = g_build_filename(dir, "spd.bin", NULL);
    board_path = g_build_filename(dir, "board.bin", NULL);
    spd[0] = 64;
    spd[63] = 64;
    memset(spd + 64, 0x37, 64);
    memset(board, 0x83, sizeof(board) - 1);
    board[sizeof(board) - 1] = 0xd0;
    g_assert_true(g_file_set_contents(spd_path, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(board_path, (char *)board,
                                      sizeof(board), &error));
    g_assert_no_error(error);
    s = start_files(spd_path, board_path, "", "", "");
    {
        const uint8_t unavailable[] = { 0x30, 0xff, 0xff, 0xff, 0x98, 0 };

        g_assert_cmpuint(eeprom_format(s, 0, reply), ==,
                         sizeof(unavailable));
        g_assert_cmpmem(reply, sizeof(unavailable), unavailable,
                        sizeof(unavailable));
    }
    g_assert_cmpuint(eeprom_read(s, 0, 4, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 128);
    for (unsigned i = 0; i < 2; i++) {
        g_assert_cmpuint(eeprom_read(s, 0, 4, 64 * i, 64, reply), ==, 76);
        g_assert_cmphex(reply[10], ==, 64 * (1 - i));
        g_assert_cmphex(reply[11], ==, 0xc0);
        g_assert_cmpmem(reply + 12, 64, spd + 64 * i, 64);
    }
    /*
     * 116 bytes fill the 128-byte frame; 117 answers the declared minus 105.
     */
    g_assert_cmpuint(eeprom_read(s, 0, 4, 0, 116, reply), ==, 128);
    g_assert_cmpmem(reply + 12, 116, spd, 116);
    g_assert_cmpuint(eeprom_read(s, 0, 4, 0, 117, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x97);
    g_assert_cmpuint(eeprom_read(s, 0, 4, 28, 127, reply), ==, 112);
    g_assert_cmpmem(reply + 12, 100, spd + 28, 100);
    g_assert_cmpuint(eeprom_read(s, 0, 2, 0, 64, reply), ==, 29);
    g_assert_cmpmem(reply + 12, sizeof(board), board, sizeof(board));
    g_assert_cmpuint(eeprom_read(s, 1, 4, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    g_assert_cmpuint(eeprom_read(s, 0, 4, 129, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x97);
    /*
     * Component 6 is beyond the table; an absent component answers minus 104
     * before any range check; area 5 on a present one is minus 105.
     */
    g_assert_cmpuint(eeprom_read(s, 6, 4, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    g_assert_cmpuint(eeprom_read(s, 1, 5, 200, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    g_assert_cmpuint(eeprom_read(s, 0, 5, 0, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x97);
    /* An offset at or past the area is out of range. */
    g_assert_cmpuint(eeprom_read(s, 0, 4, 128, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x97);
    {
        /* Five arguments are served as four; three answer minus 100. */
        uint8_t five[33] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 6, 5 };
        uint8_t three[23] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 6, 3 };

        five[12] = 0;
        five[17] = 4;
        five[27] = 64;
        five[32] = 9;
        send_frame(s, five, sizeof(five), false);
        g_assert_cmpuint(receive(s, reply), ==, 76);
        three[12] = 0;
        three[17] = 4;
        send_frame(s, three, sizeof(three), false);
        g_assert_cmpuint(receive(s, reply), ==, 6);
        g_assert_cmphex(reply[4], ==, 0x9c);
    }
    qtest_quit(s);
    spd[63]++;
    g_assert_true(g_file_set_contents(spd_path, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    s = start_files(spd_path, board_path, "", "", "");
    g_assert_cmpuint(eeprom_read(s, 0, 4, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x95);
    qtest_quit(s);
    spd[63] = 192;
    g_assert_true(g_file_set_contents(spd_path, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    s = start_files(spd_path, board_path, "", "", "");
    g_assert_cmpuint(eeprom_read(s, 0, 4, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x95);
    qtest_quit(s);
    unlink(spd_path);
    unlink(board_path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_eeprom_six_entries(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-six-records-XXXXXX",
                                        &error);
    g_autofree char *spd_path = NULL;
    uint8_t spd[64] = { 0 };
    uint8_t reply[131];
    QTestState *s;

    g_assert_no_error(error);
    spd_path = g_build_filename(dir, "spd.bin", NULL);
    g_assert_true(g_file_set_contents(spd_path, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    s = qtest_initf(
        "-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
        "\"id\":\"l1c\",\"spd-eeprom\":[\"\",\"\",\"\",\"\",\"\",\"\",\"%s\"]}' "
        "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
        "\"controller\":\"l1c\"}'",
        spd_path);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    g_assert_cmpuint(eeprom_read(s, 6, 4, 0, 64, reply), ==, 76);
    g_assert_cmpmem(reply + 12, 64, spd, sizeof(spd));
    g_assert_cmpuint(eeprom_read(s, 6, 5, 200, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x97);
    qtest_quit(s);
    unlink(spd_path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_board_area_validity(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-board-area-XXXXXX",
                                        &error);
    g_autofree char *node_path = NULL, *io8_path = NULL;
    g_autofree char *chassis_path = NULL;
    uint8_t node[] = { 0x10, 0xf0 };
    uint8_t io8[] = { 0x23, 0xdd };
    uint8_t chassis[] = { 0x46, 0xba };
    uint8_t reply[131];
    QTestState *s;

    g_assert_no_error(error);
    node_path = g_build_filename(dir, "node.bin", NULL);
    io8_path = g_build_filename(dir, "io8.bin", NULL);
    chassis_path = g_build_filename(dir, "chassis.bin", NULL);
    g_assert_true(g_file_set_contents(node_path, (char *)node,
                                      sizeof(node), &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(io8_path, (char *)io8,
                                      sizeof(io8), &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(chassis_path, (char *)chassis,
                                      sizeof(chassis), &error));
    g_assert_no_error(error);

    s = start_files("", node_path, io8_path, chassis_path, "");
    g_assert_cmpuint(eeprom_read(s, 0, 2, 0, 2, reply), ==, 14);
    g_assert_cmpmem(reply + 12, 2, node, 2);
    g_assert_cmpuint(eeprom_read(s, 1, 2, 0, 2, reply), ==, 14);
    g_assert_cmpmem(reply + 12, 2, io8, 2);
    g_assert_cmpuint(eeprom_read(s, 0, 1, 0, 2, reply), ==, 14);
    g_assert_cmpmem(reply + 12, 2, chassis, 2);
    qtest_quit(s);

    node[1] = 0xf1;
    chassis[1] = 0xbb;
    g_assert_true(g_file_set_contents(node_path, (char *)node,
                                      sizeof(node), &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(chassis_path, (char *)chassis,
                                      sizeof(chassis), &error));
    g_assert_no_error(error);
    s = start_files("", node_path, io8_path, chassis_path, "");
    g_assert_cmpuint(eeprom_read(s, 0, 2, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x95);
    g_assert_cmpuint(eeprom_read(s, 0, 2, 2, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x95);
    g_assert_cmpuint(eeprom_read(s, 0, 1, 2, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x95);
    g_assert_cmpuint(eeprom_read(s, 1, 2, 0, 2, reply), ==, 14);
    g_assert_cmpmem(reply + 12, 2, io8, 2);
    qtest_quit(s);

    unlink(node_path);
    unlink(io8_path);
    unlink(chassis_path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}


static QTestState *start_expansion_records(const char *path,
                                          const char *bic1,
                                          const char *extra)
{
    QTestState *s = qtest_initf(
        "-M none -cpu R10000 -S %s -device '{\"driver\":\"sgi-l1\","
        "\"id\":\"l1c\",\"brick-type\":\"pci-expansion\","
        "\"board-record-eeprom\":[\"%s\",\"%s\",\"%s\",\"%s\"]}' "
        "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\", "
        "\"controller\":\"l1c\"}'",
        extra, path, path, path, bic1);

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    return s;
}

static QTestState *start_expansion(const char *path, const char *extra)
{
    return start_expansion_records(path, "", extra);
}

static void expect_expansion_identity(QTestState *s)
{
    uint8_t reply[131];
    const uint8_t expected[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x41, 0, 0, 0, 0, 0x25
    };

    g_assert_cmpuint(general(s, 3, NULL, 0, 0, reply), ==, sizeof(expected));
    g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
}

static void test_expansion_records(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-expansion-XXXXXX", &error);
    g_autofree char *path = NULL;
    uint8_t image[512] = { 1, 2, 0, 0, 0, 0, 0, 0xfd };
    uint8_t reply[131];
    const uint32_t valid[] = { 1, 0, 0, 16, 8, 1, 1, 0, 0 };
    const uint32_t absent_area[] = { 1, 0, 0, 0, 8, 1, 1, 1, 0 };
    const uint8_t absent[] = { 0x30, 0xff, 0xff, 0xff, 0x98, 0 };
    const uint8_t invalid[] = { 0x30, 0xff, 0xff, 0xff, 0x95, 0 };
    const uint8_t unsupported[] = { 0x30, 0xff, 0xff, 0xff, 0x9c, 0 };
    QTestState *s;

    g_assert_no_error(error);
    path = g_build_filename(dir, "synthetic-board.bin", NULL);
    /* The area ends at byte 32, below the product's configured capacity. */
    image[18] = 4;
    image[31] = 0xfc;
    g_assert_true(g_file_set_contents(path, (char *)image, 32, &error));
    g_assert_no_error(error);
    s = start_expansion(path, "");
    expect_expansion_identity(s);
    for (unsigned component = 0; component < 3; component++) {
        expect_format(s, component, valid, G_N_ELEMENTS(valid));
        g_assert_cmpuint(eeprom_read(s, component, 3, 0, 16, reply), ==, 28);
        g_assert_cmpmem(reply + 12, 16, image + 16, 16);
        /* Board positions never acquire a compute SPD area. */
        g_assert_cmpuint(eeprom_read(s, component, 4, 0, 1, reply), ==, 6);
        g_assert_cmpmem(reply, 6, absent, 6);
    }
    for (unsigned component = 3; component < 6; component++) {
        g_assert_cmpuint(eeprom_read(s, component, 5, 999, 1, reply), ==, 6);
        g_assert_cmpmem(reply, 6, absent, 6);
    }
    for (unsigned code = 0x2002; code <= 0x2004; code++) {
        g_assert_cmpuint(general(s, code, NULL, 0, 0, reply), ==, 6);
        g_assert_cmpmem(reply, 6, unsupported, 6);
    }
    qtest_system_reset(s);
    expect_expansion_identity(s);
    expect_format(s, 2, valid, G_N_ELEMENTS(valid));
    qtest_quit(s);

    /* A checksummed area ending at 512 is rejected by the strict bound. */
    memset(image, 0, sizeof(image));
    memcpy(image, (uint8_t[]){ 1, 62, 0, 0, 0, 0, 0, 0xc1 }, 8);
    memcpy(image + 496, (uint8_t[]){ 1, 2, 0, 0, 0, 0, 0, 0xfd }, 8);
    g_assert_true(g_file_set_contents(path, (char *)image, 512, &error));
    g_assert_no_error(error);
    s = start_expansion(path, "");
    expect_format(s, 2, absent_area, G_N_ELEMENTS(absent_area));
    qtest_quit(s);

    image[7]++;
    g_assert_true(g_file_set_contents(path, (char *)image, 512, &error));
    g_assert_no_error(error);
    s = start_expansion(path, "");
    /* Stored invalid status precedes the offset check. */
    g_assert_cmpuint(eeprom_read(s, 2, 0, 999, 1, reply), ==, 6);
    g_assert_cmpmem(reply, 6, invalid, 6);
    qtest_quit(s);
    unlink(path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_expansion_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-expansion-migrate-XXXXXX",
                                        &error);
    g_autofree char *socket = NULL, *uri = NULL, *path = NULL;
    const uint8_t image[32] = { 1, 0, 0, 0, 0, 0, 0, 0xff };
    const uint32_t valid[] = { 1, 0, 0, 0, 8, 1, 1, 1, 0 };
    QTestState *from, *to;

    g_assert_no_error(error);
    path = g_build_filename(dir, "synthetic-board.bin", NULL);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    g_assert_true(g_file_set_contents(path, (char *)image, sizeof(image),
                                      &error));
    g_assert_no_error(error);
    from = start_expansion_records(path, path, "");
    to = start_expansion("", "-incoming defer");
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    expect_expansion_identity(to);
    expect_format(to, 2, valid, G_N_ELEMENTS(valid));
    expect_format(to, 3, valid, G_N_ELEMENTS(valid));
    qtest_quit(from);
    qtest_quit(to);
    unlink(path);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}


static void test_expansion_input_refusal(void)
{
    if (g_test_subprocess()) {
        qtest_initf("-M none -cpu R10000 -S -device "
                    "'{\"driver\":\"sgi-l1\",\"brick-type\":"
                    "\"pci-expansion\",%s}'", g_getenv("L1_EXPANSION_INPUT"));
        return;
    }
    {
        const char *inputs[] = {
            "\"spd-record-eeprom\":[\"\",\"\",\"missing\"]",
            "\"board-record-eeprom\":[\"\",\"\",\"\",\"\",\"missing\"]",
            "\"board-eeprom\":[\"missing\"]",
            "\"chassis-eeprom\":[\"missing\"]",
            "\"spd-eeprom\":[\"missing\"]",
        };

        for (unsigned i = 0; i < G_N_ELEMENTS(inputs); i++) {
            g_setenv("L1_EXPANSION_INPUT", inputs[i], TRUE);
            g_test_trap_subprocess(NULL, 0, 0);
            g_test_trap_assert_failed();
            g_test_trap_assert_stderr(
                "*accepts only four selected board records*");
        }
        g_unsetenv("L1_EXPANSION_INPUT");
    }
}


static void test_expansion_oversize_refusal(void)
{
    if (g_test_subprocess()) {
        start_expansion(g_getenv("L1_EXPANSION_FILE"), "");
        return;
    }
    {
        GError *error = NULL;
        g_autofree char *dir = g_dir_make_tmp("sn1-l1-oversize-XXXXXX", &error);
        g_autofree char *path = NULL;
        const uint8_t image[513] = { 1, 0, 0, 0, 0, 0, 0, 0xff };

        g_assert_no_error(error);
        path = g_build_filename(dir, "synthetic-oversize.bin", NULL);
        g_assert_true(g_file_set_contents(path, (char *)image, sizeof(image),
                                          &error));
        g_assert_no_error(error);
        g_setenv("L1_EXPANSION_FILE", path, TRUE);
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*selected EEPROM record length is invalid*");
        g_unsetenv("L1_EXPANSION_FILE");
        unlink(path);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
}

static void test_expansion_migration_mismatch(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-profile-mismatch-XXXXXX",
                                        &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start_expansion("", "");
    to = qtest_init("-M none -cpu R10000 -S -incoming defer "
                    "-device sgi-l1,id=l1c" UART);
    qtest_set_expected_status(to, EXIT_FAILURE);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    qtest_wait_qemu(to);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_profile_migration(gconstpointer opaque)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-profile-mismatch-XXXXXX",
                                        &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    unsigned selection = GPOINTER_TO_UINT(opaque);
    static const char *const profiles[] = {
        "ip34", "unknown", "ip45", "ip35", "ip37", "pci-expansion",
        "router",
    };
    const char *source = profiles[selection == G_N_ELEMENTS(profiles) ? 2 :
                                  selection % G_N_ELEMENTS(profiles)];
    const char *destination = selection < G_N_ELEMENTS(profiles) ? source :
        profiles[selection == G_N_ELEMENTS(profiles) ? 1 : 2];
    bool mismatch = selection >= G_N_ELEMENTS(profiles);

    from = qtest_initf("-M none -cpu R10000 -S -device "
                      "sgi-l1,id=l1c,brick-type=%s" UART, source);
    to = qtest_initf("-M none -cpu R10000 -S -incoming defer -device "
                    "sgi-l1,id=l1c,brick-type=%s" UART, destination);
    if (mismatch) {
        qtest_set_expected_status(to, EXIT_FAILURE);
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    if (mismatch) {
        qtest_wait_qemu(to);
    } else {
        sgi_wait_migration(from, "completed");
        sgi_wait_migration(to, "completed");
    }
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_port_speed_migration(void)
{
    for (unsigned test = 0; test < 2; test++) {
        bool mismatch = test != 0;
        GError *error = NULL;
        g_autofree char *dir = g_dir_make_tmp("sn1-l1-port-speed-XXXXXX",
                                            &error);
        g_autofree char *socket = NULL, *uri = NULL;
        QTestState *from, *to;

        g_assert_no_error(error);
        socket = g_build_filename(dir, "migration.sock", NULL);
        uri = g_strdup_printf("unix:%s", socket);
        from = qtest_init("-M none -cpu R10000 -S -device "
                          "sgi-l1,id=l1c,port-speed-first=1" UART);
        to = qtest_initf("-M none -cpu R10000 -S -incoming defer -device "
                         "sgi-l1,id=l1c,port-speed-first=%u" UART,
                         mismatch ? 0 : 1);
        qtest_sysbus_mmio_map(to, PATH, 0, BASE);
        if (mismatch) {
            qtest_set_expected_status(to, EXIT_FAILURE);
        }
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        if (mismatch) {
            qtest_wait_qemu(to);
        } else {
            uint8_t reply[131];
            const uint8_t expected[] = {
                0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0
            };

            sgi_wait_migration(from, "completed");
            sgi_wait_migration(to, "completed");
            g_assert_cmpuint(general(to, 0x000a, NULL, 0, 0, reply), ==,
                             sizeof(expected));
            g_assert_cmpmem(reply, sizeof(expected), expected,
                            sizeof(expected));
        }
        qtest_quit(to);
        qtest_quit(from);
        unlink(socket);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
}

static void test_selected_board(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-selected-board-XXXXXX",
                                        &error);
    g_autofree char *path = NULL;
    uint8_t image[64] = { 0 }, reply[131];
    const uint8_t area[] = { 1, 1, 0, 0, 0, 0, 0, 0xfe };
    const uint8_t iua_reply[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0x88,
        1, 1, 0, 0, 0, 0, 0, 0xfe
    };
    const uint32_t all_ok[] = { 1, 8, 8, 8, 8, 0, 0, 0, 0 };
    const uint32_t rounded[] = { 1, 0, 0, 16, 8, 1, 1, 0, 0 };
    const uint32_t equal_capacity[] = { 1, 0, 0, 0, 8, 1, 1, 1, 0 };
    const uint32_t bad_iua[] = { 1, 0, 0, 0, 8, 1, 1, 3, 0 };
    const uint8_t invalid[] = { 0x30, 0xff, 0xff, 0xff, 0x95, 0 };
    const uint8_t too_high[] = { 0x30, 0xff, 0xff, 0xff, 0x97, 0 };
    QTestState *s;

    g_assert_no_error(error);
    path = g_build_filename(dir, "board.bin", NULL);
    memcpy(image, (uint8_t[]){ 1, 2, 3, 4, 0, 0, 0, 0xf6 }, 8);
    memcpy(image + 16, area, 8);
    memcpy(image + 24, area, 8);
    memcpy(image + 32, area, 8);
    g_assert_true(g_file_set_contents(path, (char *)image,
                                      sizeof(image), &error));
    g_assert_no_error(error);
    s = start_selected(path, "", "");
    expect_format(s, 0, all_ok, G_N_ELEMENTS(all_ok));
    {
        const uint8_t missing[] = { 0x30, 0xff, 0xff, 0xff, 0x9c, 0 };
        const uint8_t absent[] = { 0x30, 0xff, 0xff, 0xff, 0x98, 0 };

        g_assert_cmpuint(general(s, 7, NULL, 0, 0, reply), ==,
                         sizeof(missing));
        g_assert_cmpmem(reply, sizeof(missing), missing, sizeof(missing));
        g_assert_cmpuint(eeprom_format(s, 6, reply), ==, sizeof(absent));
        g_assert_cmpmem(reply, sizeof(absent), absent, sizeof(absent));
    }
    g_assert_cmpuint(eeprom_read(s, 0, 3, 0, 8, reply), ==,
                     sizeof(iua_reply));
    g_assert_cmpmem(reply, sizeof(iua_reply), iua_reply,
                    sizeof(iua_reply));
    for (unsigned area_index = 0; area_index < 3; area_index++) {
        unsigned area_code = area_index == 0 ? 0 : area_index == 1 ? 1 : 2;
        g_assert_cmpuint(eeprom_read(s, 0, area_code, 0, 8, reply), ==, 20);
        g_assert_cmpmem(reply + 12, 8,
                        area_code == 0 ? image : area, 8);
    }
    g_assert_cmpuint(eeprom_format(s, 256, reply), ==, sizeof(too_high));
    g_assert_cmpmem(reply, sizeof(too_high), too_high, sizeof(too_high));
    qtest_quit(s);

    memset(image, 0, sizeof(image));
    memcpy(image, (uint8_t[]){ 1, 2, 0, 0, 0, 0, 0, 0xfd }, 8);
    image[18] = 4;
    image[31] = 0xfc;
    g_assert_true(g_file_set_contents(path, (char *)image,
                                      sizeof(image), &error));
    g_assert_no_error(error);
    s = start_selected(path, "", "");
    expect_format(s, 0, rounded, G_N_ELEMENTS(rounded));
    g_assert_cmpuint(eeprom_read(s, 0, 3, 0, 16, reply), ==, 28);
    g_assert_cmpmem(reply + 12, 16, image + 16, 16);
    qtest_quit(s);

    g_assert_true(g_file_set_contents(path, (char *)image, 32, &error));
    g_assert_no_error(error);
    s = start_selected(path, "", "");
    expect_format(s, 0, equal_capacity, G_N_ELEMENTS(equal_capacity));
    g_assert_cmpuint(eeprom_read(s, 0, 3, 99, 1, reply), ==,
                     sizeof(invalid));
    g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    qtest_quit(s);

    image[18] = 3;
    image[23] = 0xfe;
    g_assert_true(g_file_set_contents(path, (char *)image,
                                      sizeof(image), &error));
    g_assert_no_error(error);
    s = start_selected(path, "", "");
    expect_format(s, 0, bad_iua, G_N_ELEMENTS(bad_iua));
    g_assert_cmpuint(eeprom_read(s, 0, 3, 99, 1, reply), ==,
                     sizeof(invalid));
    g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    qtest_quit(s);

    unlink(path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_selected_spd(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-selected-spd-XXXXXX",
                                        &error);
    g_autofree char *path = NULL;
    uint8_t spd[160] = { 0 }, reply[131];
    const uint8_t valid[] = {
        0x30, 0, 0, 0, 0, 3, 0, 0, 0, 0, 2,
        0, 0, 0, 0, 0xa0, 0, 0, 0, 0, 0
    };
    const uint8_t failed[] = {
        0x30, 0, 0, 0, 0, 3, 0, 0, 0, 0, 2,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 3
    };
    const uint8_t invalid[] = { 0x30, 0xff, 0xff, 0xff, 0x95, 0 };
    const uint8_t dropped[] = { 0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x2b };
    const uint8_t probe[] = { 0x30, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0xa0 };
    const uint8_t first_chunk[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x60, 0xc0
    };
    const uint8_t second_chunk[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x20, 0xc0
    };
    const uint8_t final_chunk[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0xa0
    };
    QTestState *s;

    g_assert_no_error(error);
    path = g_build_filename(dir, "spd.bin", NULL);
    spd[0] = 0x40;
    spd[63] = 0x40;
    memset(spd + 64, 0x5a, 96);
    g_assert_true(g_file_set_contents(path, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    s = start_selected("", path, "");
    g_assert_cmpuint(eeprom_format(s, 2, reply), ==, sizeof(valid));
    g_assert_cmpmem(reply, sizeof(valid), valid, sizeof(valid));
    g_assert_cmpuint(eeprom_read(s, 2, 4, 0, 0, reply), ==,
                     sizeof(probe));
    g_assert_cmpmem(reply, sizeof(probe), probe, sizeof(probe));
    g_assert_cmpuint(eeprom_read(s, 2, 4, 0, 64, reply), ==, 76);
    g_assert_cmpmem(reply, sizeof(first_chunk), first_chunk,
                    sizeof(first_chunk));
    g_assert_cmphex(reply[12], ==, 0x40);
    for (unsigned i = 13; i < 75; i++) {
        g_assert_cmphex(reply[i], ==, 0);
    }
    g_assert_cmphex(reply[75], ==, 0x40);
    g_assert_cmpuint(eeprom_read(s, 2, 4, 64, 64, reply), ==, 76);
    g_assert_cmpmem(reply, sizeof(second_chunk), second_chunk,
                    sizeof(second_chunk));
    for (unsigned i = 12; i < 76; i++) {
        g_assert_cmphex(reply[i], ==, 0x5a);
    }
    g_assert_cmpuint(eeprom_read(s, 2, 4, 128, 64, reply), ==, 44);
    g_assert_cmpmem(reply, sizeof(final_chunk), final_chunk,
                    sizeof(final_chunk));
    for (unsigned i = 12; i < 44; i++) {
        g_assert_cmphex(reply[i], ==, 0x5a);
    }
    g_assert_cmpuint(eeprom_read(s, 2, 4, 0, 117, reply), ==,
                     sizeof(dropped));
    g_assert_cmpmem(reply, sizeof(dropped), dropped, sizeof(dropped));
    qtest_quit(s);

    spd[63] = 0x41;
    g_assert_true(g_file_set_contents(path, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    s = start_selected("", path, "");
    g_assert_cmpuint(eeprom_format(s, 2, reply), ==, sizeof(failed));
    g_assert_cmpmem(reply, sizeof(failed), failed, sizeof(failed));
    g_assert_cmpuint(eeprom_read(s, 2, 4, 200, 0, reply), ==,
                     sizeof(invalid));
    g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    qtest_quit(s);
    unlink(path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_selected_raw_conflict(void)
{
    const char *path = g_getenv("L1_SELECTED_CONFLICT_PATH");
    const char *kind = g_getenv("L1_SELECTED_CONFLICT_KIND");

    if (g_test_subprocess()) {
        if (!strcmp(kind, "board")) {
            qtest_initf(
                "-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
                "\"id\":\"l1c\",\"board-record-eeprom\":[\"%s\"],"
                "\"board-eeprom\":[\"%s\"]}'" , path, path);
        } else {
            qtest_initf(
                "-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
                "\"id\":\"l1c\",\"spd-record-eeprom\":[\"\","
                "\"\",\"%s\"],\"spd-eeprom\":[\"\",\"\",\"%s\"]}'",
                path, path);
        }
        return;
    }
    {
        GError *error = NULL;
        g_autofree char *dir = g_dir_make_tmp("sn1-l1-mixed-files-XXXXXX",
                                            &error);
        g_autofree char *board_path = NULL, *spd_path = NULL;
        uint8_t board[64] = { 1, 0, 0, 0, 0, 0, 0, 0xff };
        uint8_t spd[160] = { 0 };

        g_assert_no_error(error);
        board_path = g_build_filename(dir, "board.bin", NULL);
        spd_path = g_build_filename(dir, "spd.bin", NULL);
        g_assert_true(g_file_set_contents(board_path, (char *)board,
                                          sizeof(board), &error));
        g_assert_no_error(error);
        g_assert_true(g_file_set_contents(spd_path, (char *)spd,
                                          sizeof(spd), &error));
        g_assert_no_error(error);
        g_setenv("L1_SELECTED_CONFLICT_PATH", board_path, TRUE);
        g_setenv("L1_SELECTED_CONFLICT_KIND", "board", TRUE);
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*conflicts with raw area file*");
        g_setenv("L1_SELECTED_CONFLICT_PATH", spd_path, TRUE);
        g_setenv("L1_SELECTED_CONFLICT_KIND", "spd", TRUE);
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*conflicts with raw area file*");
        g_unsetenv("L1_SELECTED_CONFLICT_PATH");
        g_unsetenv("L1_SELECTED_CONFLICT_KIND");
        unlink(board_path);
        unlink(spd_path);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
}

static void test_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-migrate-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    uint8_t reply[131];
    uint16_t crc = 0xffff;
    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = qtest_init("-M none -cpu R10000 "
                      "-device sgi-l1,id=l1c,brick-type-code=0x61" UART
                      " -S");
    qtest_sysbus_mmio_map(from, PATH, 0, BASE);
    to = qtest_init("-M none -cpu R10000 "
                    "-device sgi-l1,id=l1c,brick-type-code=0x43" UART
                    " -S -incoming defer");
    qtest_sysbus_mmio_map(to, PATH, 0, BASE);
    send_frame(from, request, sizeof(request), false);
    qtest_writeq(from, BASE, 0x7e);
    for (unsigned i = 0; i < 4; i++) {
        crc = fcs(crc, request[i]);
        put(from, request[i]);
    }
    qtest_writeq(from, BASE + 0x18, 3);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    /* The source completes when its state is sent, not when it is loaded. */
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, BASE + 0x18), ==, 3);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[15], ==, 0x61);
    for (unsigned i = 4; i < sizeof(request); i++) {
        crc = fcs(crc, request[i]);
        put(to, request[i]);
    }
    crc = ~crc;
    put(to, crc);
    put(to, crc >> 8);
    qtest_writeq(to, BASE, 0x7e);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[15], ==, 0x61);
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_eeprom_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-record-migrate-XXXXXX",
                                         &error);
    g_autofree char *socket = NULL, *uri = NULL;
    g_autofree char *source = NULL, *destination = NULL;
    QTestState *from, *to;
    uint8_t reply[131];
    const uint8_t source_bytes[] = { 0xa5, 0x7e, 0xdd };
    const uint8_t destination_bytes[] = { 0x33, 0xce };
    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    source = g_build_filename(dir, "source.bin", NULL);
    destination = g_build_filename(dir, "destination.bin", NULL);
    g_assert_true(g_file_set_contents(source, (char *)source_bytes,
                                      sizeof(source_bytes), &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(destination, (char *)destination_bytes,
                                      sizeof(destination_bytes), &error));
    g_assert_no_error(error);
    from = start_files("", source, "", "", "");
    to = start_files("", destination, "", "", "-incoming defer");
    g_assert_cmpuint(eeprom_read(to, 0, 2, 0, 64, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x95);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    g_assert_cmpuint(eeprom_read(to, 0, 2, 0, 64, reply), ==, 15);
    g_assert_cmpmem(reply + 12, 3, source_bytes, 3);
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    unlink(source);
    unlink(destination);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_selected_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-selected-migrate-XXXXXX",
                                        &error);
    g_autofree char *socket = NULL, *uri = NULL;
    g_autofree char *from_board = NULL, *to_board = NULL;
    g_autofree char *from_spd = NULL, *to_spd = NULL;
    uint8_t board[64] = { 0 }, spd[160] = { 0 }, reply[131];
    const uint32_t board_ok[] = { 1, 0, 0, 8, 8, 1, 1, 0, 0 };
    const uint32_t board_bad[] = { 1, 0, 0, 0, 8, 1, 1, 1, 3 };
    const uint8_t spd_failed[] = {
        0x30, 0, 0, 0, 0, 3, 0, 0, 0, 0, 2,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 3
    };
    const uint8_t iua[] = { 1, 1, 0, 0, 0, 0, 0, 0xfe };
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from_board = g_build_filename(dir, "from-board.bin", NULL);
    to_board = g_build_filename(dir, "to-board.bin", NULL);
    from_spd = g_build_filename(dir, "from-spd.bin", NULL);
    to_spd = g_build_filename(dir, "to-spd.bin", NULL);
    memcpy(board, (uint8_t[]){ 1, 2, 0, 0, 0, 0, 0, 0xfd }, 8);
    memcpy(board + 16,
           (uint8_t[]){ 1, 1, 0, 0, 0, 0, 0, 0xfe }, 8);
    g_assert_true(g_file_set_contents(from_board, (char *)board,
                                      sizeof(board), &error));
    g_assert_no_error(error);
    board[7]++;
    g_assert_true(g_file_set_contents(to_board, (char *)board,
                                      sizeof(board), &error));
    g_assert_no_error(error);
    spd[63] = 1;
    g_assert_true(g_file_set_contents(from_spd, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);
    spd[63] = 0;
    g_assert_true(g_file_set_contents(to_spd, (char *)spd,
                                      sizeof(spd), &error));
    g_assert_no_error(error);

    from = start_selected(from_board, from_spd, "");
    to = start_selected(to_board, to_spd, "-incoming defer");
    expect_format(to, 0, board_bad, G_N_ELEMENTS(board_bad));
    expect_format(from, 0, board_ok, G_N_ELEMENTS(board_ok));
    g_assert_cmpuint(eeprom_format(from, 2, reply), ==,
                     sizeof(spd_failed));
    g_assert_cmpmem(reply, sizeof(spd_failed), spd_failed,
                    sizeof(spd_failed));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    expect_format(to, 0, board_ok, G_N_ELEMENTS(board_ok));
    g_assert_cmpuint(eeprom_read(to, 0, 3, 0, 8, reply), ==, 20);
    g_assert_cmpmem(reply + 12, 8, iua, sizeof(iua));
    g_assert_cmpuint(eeprom_format(to, 2, reply), ==,
                     sizeof(spd_failed));
    g_assert_cmpmem(reply, sizeof(spd_failed), spd_failed,
                    sizeof(spd_failed));
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    unlink(from_board);
    unlink(to_board);
    unlink(from_spd);
    unlink(to_spd);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void console_expect(int fd, const char *expected)
{
    g_autofree char *actual = g_malloc(strlen(expected) + 1);
    size_t length = strlen(expected), offset = 0;
    while (offset < length) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        ssize_t n;
        g_assert_cmpint(poll(&pfd, 1, SGI_WAIT_S * 1000), ==, 1);
        n = read(fd, actual + offset, length - offset);
        g_assert_cmpint(n, >, 0);
        offset += n;
    }
    actual[length] = 0;
    g_assert_cmpstr(actual, ==, expected);
}

static void console_send(int fd, const char *text)
{
    g_assert_cmpint(write(fd, text, strlen(text)), ==, strlen(text));
}

static void assert_display(QTestState *s, const char *expected);
static uint32_t node_position(QTestState *s, uint32_t address);

#define ID "001c01"
#define PROMPT ID "-L1> "
#define ENTER_CPU0 \
    "entering console mode  " ID " CPU0, <CTRL_T> to escape to L1\r\n"
#define RETURN_CPU0 \
    "returning to console mode  " ID " CPU0, <CTRL_T> to escape to L1\r\n"
#define ESCAPE "escaping to L1 system controller\r\n" PROMPT
#define POWERING "INFO: " ID " powering up the system.\r\n" PROMPT "\r\n"
#define ENGAGED "L1 command processor engaged, <CTRL-D> to exit.\r\n" PROMPT
#define OFF_WARNING "WARNING: power appears off, console unavailable\r\n"
#define STAMP "09/07/26 00:00:00 "
#define RTC "-rtc base=2026-09-07T00:00:00,clock=vm"

static QTestState *console_start(int *fd, const char *props,
                                 const char *extra)
{
    int sv[2];
    QTestState *s;

    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), ==, 0);
    s = qtest_initf("-M none -cpu R10000 -S %s "
                    "-chardev socket,id=console,fd=%d "
                    "-device sgi-l1,id=l1c,chardev=console%s" UART,
                    extra, sv[1], props);
    close(sv[1]);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    *fd = sv[0];
    return s;
}

static void console_frame(QTestState *s, uint8_t *reply, size_t expected)
{
    SgiWait w;

    sgi_wait_start(&w, "L1 frame received");
    while (!(qtest_readq(s, BASE + 0x28) & 1)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmpuint(receive(s, reply), ==, expected);
}

static const char *status(QTestState *s)
{
    static char text[32];
    g_autoptr(QDict) reply = qtest_qmp(s, "{'execute':'query-status'}");
    pstrcpy(text, sizeof(text),
            qdict_get_str(qdict_get_qdict(reply, "return"), "status"));
    return text;
}

static void wait_running(QTestState *s)
{
    SgiWait w;

    sgi_wait_start(&w, "machine running");
    while (strcmp(status(s), "running")) {
        sgi_wait_pause(&w, 1000);
    }
    qtest_qmp_assert_success(s, "{'execute':'stop'}");
}

static void test_console(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "");
    uint8_t reply[131];
    /* The PROM prints on its CPU's subchannel, which keeps input there. */
    const uint8_t output[] = { 0x40, 'P', 'R', 'O', 'M' };

    console_expect(fd, POWERING ENTER_CPU0);
    send_frame(s, output, sizeof(output), false);
    console_expect(fd, "PROM");
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    console_send(fd, "x");
    console_frame(s, reply, 2);
    g_assert_cmphex(reply[0], ==, 0);
    g_assert_cmphex(reply[1], ==, 'x');
    console_send(fd, "\024");
    console_expect(fd, ESCAPE);
    console_send(fd, "version\r");
    console_expect(fd, "L1 protocol responder; "
                       "firmware revision unavailable\r\n" RETURN_CPU0);
    console_send(fd, "\004");
    console_frame(s, reply, 2);
    g_assert_cmphex(reply[0], ==, 0);
    g_assert_cmphex(reply[1], ==, 4);
    console_send(fd, "\024l1\r");
    console_expect(fd, ESCAPE ENGAGED);
    console_send(fd, "bogus\r");
    console_expect(fd, "ERROR: command not found.\r\n" PROMPT);
    console_send(fd, "\004");
    console_expect(fd, ENTER_CPU0);
    console_send(fd, "\024bogus\r");
    console_expect(fd, ESCAPE "ERROR: command not found.\r\n" RETURN_CPU0);
    qtest_quit(s);
    close(fd);
}

static void test_fresh_off(void)
{
    int fd;
    QTestState *s = console_start(&fd, ",auto-power=off", RTC);

    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    console_send(fd, "display\r");
    console_expect(fd, "revision: 2.0\r\n"
                       "line 1: \"" ID "     /\"\r\n"
                       "line 2: \"L1 running  \"\r\n"
                       "leds:  PWR=off   SERVICE=off     FAULT=off\r\n" PROMPT);
    console_send(fd, "power check\r");
    console_expect(fd, "power appears off\r\n" PROMPT);
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n" PROMPT);
    console_send(fd, "\004");
    console_expect(fd, ENTER_CPU0);
    console_send(fd, "x");
    console_expect(fd, OFF_WARNING);
    console_send(fd, "y");
    sgi_wait_socket_read(fd);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    console_send(fd, "\024power up\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    wait_running(s);
    assert_display(s, "Powered Up");
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "power up (COMMAND)\r\n" RETURN_CPU0);
    qtest_quit(s);
    close(fd);
}

static char *console_read_until(int fd, const char *end)
{
    GString *text = g_string_new(NULL);
    size_t end_length = strlen(end);

    while (text->len < end_length ||
           strcmp(text->str + text->len - end_length, end)) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        char c;

        g_assert_cmpint(poll(&pfd, 1, SGI_WAIT_S * 1000), ==, 1);
        g_assert_cmpint(read(fd, &c, 1), ==, 1);
        g_string_append_c(text, c);
    }
    g_string_truncate(text, text->len - end_length);
    return g_string_free(text, FALSE);
}

/*
 * Replaces the Current column of a supply, fan or temperature row with "#".
 * A reading is a measurement, so the vectors do not carry one; the rest of
 * the line, and every other line, stays exact.
 */
static char *env_mask_readings(const char *text)
{
    g_auto(GStrv) lines = g_strsplit(text, "\r\n", -1);
    GString *out = g_string_new(NULL);

    for (char **line = lines; *line; line++) {
        size_t n = strlen(*line);
        size_t cut = 0;

        if ((strstr(*line, "Enabled") || strstr(*line, "Wait Pwr")) &&
            !strstr(*line, "%/") && !strstr(*line, "Not currently")) {
            cut = !strncmp(*line, "FAN", 3) ? 12 :
                  (*line)[n - 1] == 'F' ? 8 : 7;
        }
        if (cut) {
            g_string_append_len(out, *line, n - cut);
            g_string_append_c(out, '#');
        } else {
            g_string_append(out, *line);
        }
        if (line[1]) {
            g_string_append(out, "\r\n");
        }
    }
    return g_string_free(out, FALSE);
}

/* A supply's reading lies inside its warning limits. */
static void env_check_supply_readings(const char *text)
{
    g_auto(GStrv) lines = g_strsplit(text, "\r\n", -1);
    unsigned supplies = 0;

    for (char **line = lines; *line; line++) {
        const char *warning = strstr(*line, "10% ");
        double low, high, reading;

        if (!warning || !strstr(*line, "Enabled")) {
            continue;
        }
        g_assert_cmpint(sscanf(warning + 3, "%lf/%lf 20%% %*f/%*f %lf",
                               &low, &high, &reading), ==, 3);
        g_assert_cmpfloat(reading, >=, low);
        g_assert_cmpfloat(reading, <=, high);
        supplies++;
    }
    g_assert_cmpuint(supplies, >, 6);
}

typedef struct EnvCase {
    const char *code;
    const char *board;
    const char *part;
    const char *revision;
    const char *expected;
} EnvCase;

static const EnvCase env_ws_ip59 = {
    "57", "IP59_4CPU", "030-1989-003", "-C", ENV_WS_IP59
};
static const EnvCase env_ws_ip53 = {
    "57", "IP53_4CPU", "030-2013-001", "-D", ENV_WS_IP53
};
static const EnvCase env_2u_ip59 = {
    "55", "IP59_4CPU", "030-1989-003", "-C", ENV_2U_IP59
};
static const EnvCase env_2u_ip53 = {
    "55", "IP53_4CPU", "030-2013-001", "-D", ENV_2U_IP53
};

static const EnvCase env_q_ip59 = {
    "81", "IP59_4CPU", "030-1989-003", "-C", ENV_Q_IP59
};
static const EnvCase env_q_ip53 = {
    "81", "IP53_4CPU", "030-2013-001", "-D", ENV_Q_IP53
};

static void env_start(int *fd, QTestState **s, const EnvCase *c,
                      const char *extra)
{
    g_autofree char *props = g_strdup_printf(
        ",brick-type-code=%s,irouter-compat=on,node-board-name=%s,"
        "node-board-part=%s,node-board-revision=%s%s",
        c->code, c->board, c->part, c->revision, extra);

    *s = console_start(fd, props, "");
}

static void test_env(gconstpointer opaque)
{
    const EnvCase *c = opaque;
    g_autofree char *text = NULL;
    g_autofree char *masked = NULL;
    int fd;
    QTestState *s;

    env_start(&fd, &s, c, "");
    console_expect(fd, POWERING ENTER_CPU0);
    console_send(fd, "\024env\r");
    console_expect(fd, ESCAPE);
    text = console_read_until(fd, RETURN_CPU0);
    masked = env_mask_readings(text);
    g_assert_cmpstr(masked, ==, c->expected);
    env_check_supply_readings(text);
    qtest_quit(s);
    close(fd);
}

/*
 * The state column of every row reads "Wait Pwr" with the node off, and the
 * rows keep their format. The BEDROCK sensor is on the node, so it prints "Not
 * currently available" in place of its four values.
 */
static void test_env_unpowered(gconstpointer opaque)
{
    const EnvCase *c = opaque;
    g_autofree char *text = NULL;
    g_autofree char *masked = NULL;
    g_auto(GStrv) rows = g_strsplit(c->expected, "\r\n", -1);
    GString *expected = g_string_new(NULL);
    g_autofree char *waiting = NULL;
    int fd;
    QTestState *s;

    /* The state is right-aligned in 8 in the zone rows, in 10 in the rest. */
    for (char **row = rows; *row; row++) {
        g_auto(GStrv) pieces = g_strsplit(*row,
                                          strstr(*row, "%/") ? " Enabled" :
                                                               "   Enabled",
                                          -1);
        g_autofree char *line = g_strjoinv(strstr(*row, "%/") ? "Wait Pwr" :
                                                               "  Wait Pwr",
                                           pieces);

        if (strstr(line, " 6 BEDROCK ")) {
            g_free(line);
            line = g_strdup(" 6 BEDROCK          Wait Pwr  "
                            "Not currently available");
        }
        g_string_append(expected, line);
        if (row[1]) {
            g_string_append(expected, "\r\n");
        }
    }
    waiting = g_string_free(expected, FALSE);
    env_start(&fd, &s, c, ",auto-power=off");
    console_send(fd, "env\r");
    text = console_read_until(fd, PROMPT);
    masked = env_mask_readings(text);
    g_assert_cmpstr(masked, ==, waiting);
    qtest_quit(s);
    close(fd);
}

/* Runs one console line and returns what it printed before the prompt. */
static char *env_run(int fd, const char *line)
{
    g_autofree char *input = g_strdup_printf("%s\r", line);

    console_send(fd, input);
    return console_read_until(fd, PROMPT);
}

#define ENV_RUNNING "Environmental monitoring is enabled and running.\r\n"
#define ENV_STARS "************************************************\r\n"
#define ENV_DISABLED \
    "\r\n" ENV_STARS \
    "ATTENTION: Environmental monitoring is disabled!\r\n" ENV_STARS
#define ENV_FAILSAFES \
    "\r\n" \
    "!!!!!!!!!!!!!!!!  WARNING  !!!!!!!!!!!!!!!!!!!!!\r\n" \
    "ALL TEMPERATURE MONITORING FAILSAFES DISABLED!!\r\n" \
    "(to re-enable, use \"env on\" or \"env temp on\")\r\n" \
    "!!!!!!!!!!!!!!!!  WARNING  !!!!!!!!!!!!!!!!!!!!!\r\n"
#define ENV_OVERTEMP_WARNING \
    "WARNING: environmental monitoring is disabled (with 'env off') and\r\n" \
    "temperature monitoring is explicitly disabled (with 'env temp off');\r\n" \
    "**** OVERTEMP SHUTDOWN IS DISABLED!!! ****\r\n"
#define FAN_AUTO_DISABLED "Automatic fan control is disabled\r\n"
#define ENV_MONITOR_ONLY \
    "**** MONITOR-ONLY, NO BRICK SHUTDOWN ON POWER FAULTS ****\r\n"

#define CHIMERA_PROPS(code, board) \
    ",brick-type-code=" code ",irouter-compat=on,node-board-name=" board \
    ",node-board-part=030-1989-003,node-board-revision=-C," \
    "brick-serial=XQ4471,system-serial=SZ900213,auto-power=off"

/*
 * The "config" command: one line per attachment position, ":%-2d %c " and the
 * brick name, then a label. A single Chimera brick has only itself.
 */
static void test_chimera_config(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), "");
    g_autofree char *reply = NULL;

    reply = env_run(fd, "config");
    g_assert_cmpstr(reply, ==, ":0  - 001c01 (local)\r\n");
    g_free(reply);
    reply = env_run(fd, "cfg");
    g_assert_cmpstr(reply, ==, ":0  - 001c01 (local)\r\n");
    qtest_quit(s);
    close(fd);
}

/*
 * The "env" forms: with monitoring off the report starts and ends with the
 * starred banner, and "env temp off" adds the failsafe banner to both. With
 * monitoring on one status line replaces them. "env on" and "env off" print
 * nothing, except that a second disabling prints the overtemp warning.
 */
static void test_env_on_off(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("55", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_autofree char *reply = NULL;

    reply = env_run(fd, "env off");
    g_assert_cmpstr(reply, ==, "");
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_DISABLED "\r\nDescription "));
    g_assert_true(g_str_has_suffix(text, "\r\n" ENV_DISABLED));
    g_free(reply);
    reply = env_run(fd, "env temp off");
    g_assert_cmpstr(reply, ==, ENV_OVERTEMP_WARNING);
    g_free(text);
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_DISABLED ENV_FAILSAFES
                                         "\r\nDescription "));
    g_assert_true(g_str_has_suffix(text, ENV_DISABLED ENV_FAILSAFES));
    g_free(text);
    text = env_run(fd, "env check");
    g_assert_cmpstr(text, ==, ENV_DISABLED ENV_FAILSAFES);
    g_free(env_run(fd, "env on"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_RUNNING "\r\nDescription "));
    g_free(text);
    text = env_run(fd, "env check");
    g_assert_cmpstr(text, ==, ENV_RUNNING);
    g_free(reply);
    reply = env_run(fd, "env temp off");
    g_assert_cmpstr(reply, ==, "");
    g_free(text);
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_RUNNING "\r\nDescription "));
    g_assert_nonnull(strstr(text, "Disabled   Disabled   60C/140F"));
    g_free(reply);
    reply = env_run(fd, "env off");
    g_assert_cmpstr(reply, ==, ENV_OVERTEMP_WARNING);
    qtest_quit(s);
    close(fd);
}

/*
 * In monitor-only mode the supply table is preceded and followed by the
 * monitor-only line. "env power on" returns to shutdown on faults.
 */
static void test_env_monitor_only(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("55", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_autofree char *plain = NULL;
    g_autofree char *reply = NULL;
    const char *tail;

    plain = env_run(fd, "env");
    reply = env_run(fd, "env power monitor");
    g_assert_cmpstr(reply, ==, "");
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_RUNNING "\r\n" ENV_MONITOR_ONLY
                                         "Description    State "));
    tail = strstr(text, "1.5V ");
    g_assert_nonnull(tail);
    tail = strstr(tail, "\r\n");
    g_assert_true(g_str_has_prefix(tail, "\r\n" ENV_MONITOR_ONLY
                                         "\r\nDescription     State "));
    g_free(env_run(fd, "env power on"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_cmpstr(text, ==, plain);
    qtest_quit(s);
    close(fd);
}

/*
 * Acknowledgements: env reset, altitude and power print nothing; the warning,
 * fault and temperature test events print "test event generated." and then an
 * ATTN line; pwrdn prints only its ATTN line; env messages prints its filter
 * and the setters repeat it with "will be"; the five-value form prints
 * "temperature limits set.". With faultsonly, events below fault severity are
 * dropped but the acknowledgement stays. Whether the acknowledgement comes
 * before the ATTN line is not recorded.
 */
static void test_env_acknowledgements(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), "");
    static const struct {
        const char *line;
        const char *reply;
    } steps[] = {
        { "env reset", "" },
        { "env altitude high", "" },
        { "env power off", "" },
        { "env test warning", "test event generated.\r\n"
          "\r\n001c01 ATTN: Environmental warning test\r\n" },
        { "env test fault", "test event generated.\r\n"
          "\r\n001c01 ATTN: Environmental fault test\r\n" },
        { "env test tmpadv", "test event generated.\r\n"
          "\r\n001c01 ATTN: Environmental advisory temp test\r\n" },
        { "env test tmpcrit", "test event generated.\r\n"
          "\r\n001c01 ATTN: Environmental critical temp test\r\n" },
        { "env test pwrdn",
          "\r\n001c01 ATTN: Environmental fault/powerdown test\r\n" },
        { "env test", "ERROR: command not found.\r\n" },
        { "env test bogus", "ERROR: command not found.\r\n" },
        { "env test 40 45 50 55 35", "temperature limits set.\r\n" },
        { "env messages", "all environmental events visible.\r\n" },
        { "env messages faultsonly",
          "only environmental faults will be visible.\r\n" },
        { "env messages", "only environmental faults visible.\r\n" },
        { "env test warning", "test event generated.\r\n" },
        { "env test fault", "test event generated.\r\n"
          "\r\n001c01 ATTN: Environmental fault test\r\n" },
        { "env messages all", "all environmental events will be visible.\r\n" },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(steps); i++) {
        g_autofree char *reply = env_run(fd, steps[i].line);

        g_assert_cmpstr(reply, ==, steps[i].reply);
    }
    qtest_quit(s);
    close(fd);
}

/*
 * Temperature limits: type 7 is 31/48/55 with maximum 60, Q is 70/71/72 and 9
 * is 70/72/74 (BEDROCK on 9 is 70/75/80); high altitude lowers advisory by 3,
 * critical by 4 and fault and maximum by 5.
 */
static void test_env_limits(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("55", "IP59_4CPU"), "");
    g_autofree char *text = NULL;

    g_free(env_run(fd, "env altitude high"));
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "28C/ 82F   44C/111F   50C/122F"));
    g_assert_null(strstr(text, "31C/"));
    g_free(env_run(fd, "env altitude low"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "31C/ 87F   48C/118F   55C/131F"));
    qtest_quit(s);
    close(fd);

    s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_free(env_run(fd, "fan auto off"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "70C/158F   71C/159F   72C/161F"));
    qtest_quit(s);
    close(fd);

    s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), "");
    g_free(env_run(fd, "fan auto off"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "70C/158F   72C/161F   74C/165F"));
    g_assert_nonnull(strstr(text, "Not currently available"));
    qtest_quit(s);
    close(fd);
}

/*
 * The "fan" command: plain fan prints "fan(s) are on." and then one "fan %d
 * %-8s rpm %d" line per fan; fan on and off print nothing; fan speed prints
 * the raw drive byte "fan %d %-8s speed: %d", which starts at each fan's low
 * level (PS 140, exhaust 210 on IP53 and the rack-mounted workstation, PCI and
 * ODY 140, N0 10). fan speed high writes 255 to a normal channel, 0 to an
 * inverted one and 31 to an N0 fan; a fan number and a value write one fan;
 * env reset restores the low levels. The zone table's current percentage
 * follows the first fan's drive byte, inverted for the NODE zone. With fan
 * auto off the fan table ends with "Automatic fan control is disabled" while
 * the zone table still prints.
 */
static void test_fan_commands(void)
{
    static const char low[] =
        "fan 0 EXHST 1  speed: 210\r\n"
        "fan 1 PS       speed: 140\r\n"
        "fan 2 PCI 1    speed: 140\r\n"
        "fan 3 PCI 2    speed: 140\r\n"
        "fan 4 ODY      speed: 140\r\n"
        "fan 5 N0 LEFT  speed: 10\r\n"
        "fan 6 N0 CNTR  speed: 10\r\n"
        "fan 7 N0 RIGHT speed: 10\r\n";
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_autofree char *reply = NULL;
    const char *fans;

    reply = env_run(fd, "fan");
    g_assert_cmpstr(reply, ==,
        "fan(s) are on.\r\n"
        "fan 0 EXHST 1  rpm 0\r\n"
        "fan 1 PS       rpm 0\r\n"
        "fan 2 PCI 1    rpm 0\r\n"
        "fan 3 PCI 2    rpm 0\r\n"
        "fan 4 ODY      rpm 0\r\n"
        "fan 5 N0 LEFT  rpm 0\r\n"
        "fan 6 N0 CNTR  rpm 0\r\n"
        "fan 7 N0 RIGHT rpm 0\r\n");
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_cmpstr(reply, ==, low);
    g_free(reply);
    reply = env_run(fd, "fan off");
    g_assert_cmpstr(reply, ==, "");
    g_free(reply);
    reply = env_run(fd, "fan");
    g_assert_true(g_str_has_prefix(reply, "fan(s) are off.\r\n"));
    g_free(env_run(fd, "fan on"));
    g_free(reply);
    reply = env_run(fd, "fan speed high");
    g_assert_cmpstr(reply, ==, "");
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_cmpstr(reply, ==,
        "fan 0 EXHST 1  speed: 0\r\n"
        "fan 1 PS       speed: 255\r\n"
        "fan 2 PCI 1    speed: 255\r\n"
        "fan 3 PCI 2    speed: 255\r\n"
        "fan 4 ODY      speed: 255\r\n"
        "fan 5 N0 LEFT  speed: 31\r\n"
        "fan 6 N0 CNTR  speed: 31\r\n"
        "fan 7 N0 RIGHT speed: 31\r\n");
    g_free(env_run(fd, "fan speed low"));
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_cmpstr(reply, ==, low);
    g_free(env_run(fd, "fan speed 1 200"));
    g_free(env_run(fd, "fan speed 0 100"));
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "78%/ 55%\r\n"));
    g_assert_nonnull(strstr(text, "61%/ 18%\r\n"));
    g_free(env_run(fd, "env reset"));
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_cmpstr(reply, ==, low);
    g_free(reply);
    reply = env_run(fd, "fan speed bogus");
    g_assert_cmpstr(reply, ==, "ERROR: command not found.\r\n");
    g_free(reply);
    reply = env_run(fd, "fan speed 8 1");
    g_assert_cmpstr(reply, ==, "ERROR: command not found.\r\n");
    g_free(text);
    text = env_run(fd, "env");
    g_assert_null(strstr(text, "Automatic fan control"));
    g_free(reply);
    reply = env_run(fd, "fan auto off");
    g_assert_cmpstr(reply, ==, "");
    g_free(text);
    text = env_run(fd, "env");
    fans = strstr(text, "N0 RIGHT");
    g_assert_nonnull(fans);
    fans = strstr(fans, "\r\n") + 2;
    g_assert_true(g_str_has_prefix(fans, FAN_AUTO_DISABLED "\r\n"
                                         "                              "
                                         "Advisory "));
    g_assert_nonnull(strstr(text, "Zone Name"));
    g_free(env_run(fd, "fan auto on"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_null(strstr(text, "Automatic fan control"));
    qtest_quit(s);
    close(fd);

    s = console_start(&fd, CHIMERA_PROPS("55", "IP59_4CPU"), "");
    g_free(reply);
    reply = env_run(fd, "fan auto off");
    g_assert_cmpstr(reply, ==, "ERROR: command not found.\r\n");
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_true(g_str_has_prefix(reply, "fan 0 EXHST 1  speed: 190\r\n"
                                          "fan 1 EXHST 2  speed: 190\r\n"
                                          "fan 2 PS       speed: 140\r\n"
                                          "fan 3 PCI 1    speed: 158\r\n"));
    qtest_quit(s);
    close(fd);

    /* The workstation's fan channels are not mapped. */
    s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), "");
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_cmpstr(reply, ==, "ERROR: command not found.\r\n");
    qtest_quit(s);
    close(fd);
}

/* The env settings migrate in their own subsection. */
static void test_env_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-env-migrate-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL, *text = NULL;
    const char *props = CHIMERA_PROPS("81", "IP59_4CPU");
    int from_fd, to_fd, sv[2];
    QTestState *from = console_start(&from_fd, props, ""), *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), ==, 0);
    to = qtest_initf("-M none -cpu R10000 -S -incoming defer "
                     "-chardev socket,id=console,fd=%d "
                     "-device sgi-l1,id=l1c,chardev=console%s" UART,
                     sv[1], props);
    close(sv[1]);
    to_fd = sv[0];
    qtest_sysbus_mmio_map(to, PATH, 0, BASE);
    g_free(env_run(from_fd, "env off"));
    g_free(env_run(from_fd, "env power monitor"));
    g_free(env_run(from_fd, "env altitude high"));
    g_free(env_run(from_fd, "env messages faultsonly"));
    g_free(env_run(from_fd, "fan auto off"));
    g_free(env_run(from_fd, "env test 40 45 50 55 35"));
    g_free(env_run(from_fd, "fan off"));
    g_free(env_run(from_fd, "fan speed 1 200"));
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    text = env_run(to_fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_DISABLED "\r\n"
                                         ENV_MONITOR_ONLY));
    g_assert_nonnull(strstr(text, "Automatic fan control is disabled"));
    /* Custom limits (50 C maximum after the altitude drop) migrated. */
    g_assert_nonnull(strstr(text, "Disabled   Disabled   50C/122F"));
    g_free(text);
    text = env_run(to_fd, "env messages");
    g_assert_cmpstr(text, ==, "only environmental faults visible.\r\n");
    g_free(text);
    text = env_run(to_fd, "fan");
    g_assert_true(g_str_has_prefix(text, "fan(s) are off.\r\n"));
    g_free(text);
    text = env_run(to_fd, "fan speed");
    g_assert_nonnull(strstr(text, "fan 1 PS       speed: 200\r\n"));
    g_assert_nonnull(strstr(text, "fan 0 EXHST 1  speed: 210\r\n"));
    qtest_quit(from);
    qtest_quit(to);
    close(from_fd);
    close(to_fd);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/*
 * The Origin 300 "brick" command: the console prints the live rack, slot and
 * partition, the unknown flash label, and an unconfigured serial as
 * EMU-UNKNOWN-BSN from source EMULATED (CONFIGURED once brick-serial is set).
 * The wire path prints the same fields.
 */
static void test_o300_console_brick(void)
{
    static const struct {
        const char *props;
        const char *expected;
    } cases[] = {
        { ",auto-power=off",
          "rack: 001, slot: 01, partition: none, type: C (IP45) "
          "[EMU-UNKNOWN flash], serial:EMU-UNKNOWN-BSN, "
          "source: EMULATED\r\n" },
        { ",partition=3,brick-serial=BSN1,auto-power=off",
          "rack: 001, slot: 01, partition: 3, type: C (IP45) "
          "[EMU-UNKNOWN flash], serial:BSN1, source: CONFIGURED\r\n" },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *reply = NULL;
        int fd;
        QTestState *s = console_start(&fd, cases[i].props, "");

        reply = env_run(fd, "brick");
        g_assert_cmpstr(reply, ==, cases[i].expected);
        qtest_quit(s);
        close(fd);
    }
}

/*
 * The "brick" command: "partition none|<n>" is accepted by the Origin 300
 * console too, and "none" answers "brick partition cleared.". The Origin 300
 * runs the same package as the Origin 3000 compute bricks, which stores,
 * records and publishes the number at once; only the rack and slot setters
 * wait for the next L1 boot (l1-brick-profiles.rst).
 */
static void test_o300_console_brick_partition(void)
{
    g_autofree char *reply = NULL;
    int fd;
    QTestState *s = console_start(&fd, ",partition=3,auto-power=off", "");

    reply = env_run(fd, "brick partition 9");
    g_assert_cmpstr(reply, ==, "brick partition set to 9.\r\n");
    g_free(reply);
    reply = env_run(fd, "brick");
    g_assert_nonnull(strstr(reply, "partition: 9,"));
    g_free(reply);
    reply = env_run(fd, "brick partition none");
    g_assert_cmpstr(reply, ==, "brick partition cleared.\r\n");
    g_free(reply);
    reply = env_run(fd, "brick partition bogus");
    g_assert_nonnull(strstr(reply, "invalid"));
    qtest_quit(s);
    close(fd);
}

/*
 * The "brick" command: no letter precedes the type name; the 2MB image prints
 * [2MB flash]; the source is EEPROM; a brick with no board-record serial
 * prints the C library's "(null)" (inferred).
 */
static void test_chimera_brick(void)
{
    static const struct {
        const char *code;
        const char *name;
    } types[] = {
        { "55", "Chimera Server" }, { "56", "Chimera Blade" },
        { "57", "Chimera WS" }, { "81", "Rackmount WS" },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(types); i++) {
        g_autofree char *props = g_strdup_printf(
            ",brick-type-code=%s,irouter-compat=on,node-board-name=IP59_4CPU,"
            "node-board-part=030-1989-003,node-board-revision=-C,"
            "brick-serial=XQ4471,auto-power=off", types[i].code);
        g_autofree char *expected = g_strdup_printf(
            "rack: 001, slot: 01, partition: none, type: %s [2MB flash], "
            "serial:XQ4471, source: EEPROM\r\n", types[i].name);
        g_autofree char *reply = NULL;
        int fd;
        QTestState *s = console_start(&fd, props, "");

        reply = env_run(fd, "brick");
        g_assert_cmpstr(reply, ==, expected);
        qtest_quit(s);
        close(fd);
    }
    {
        g_autofree char *reply = NULL;
        int fd;
        QTestState *s = console_start(&fd,
            ",brick-type-code=57,irouter-compat=on,auto-power=off", "");

        reply = env_run(fd, "brick");
        g_assert_cmpstr(reply, ==,
            "rack: 001, slot: 01, partition: none, type: Chimera WS "
            "[2MB flash], serial:(null), source: EEPROM\r\n");
        qtest_quit(s);
        close(fd);
    }
}

/*
 * The plain "serial" command: "BSN: %s    SSN: %s    Time: <date>" with the
 * date as "%m/%d/%Y %X %Z"; the zone name defaults to GMT (inferred), and the
 * "Security: OFF" suffix follows only when a security setting is non-zero,
 * which the model has none of.
 */
static void test_chimera_serial(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), RTC);
    g_autofree char *reply = NULL;

    reply = env_run(fd, "serial");
    g_assert_cmpstr(reply, ==,
                    "BSN: XQ4471    SSN: SZ900213    "
                    "Time: 09/07/2026 00:00:00 GMT\r\n");
    qtest_quit(s);
    close(fd);
}

/*
 * The "serial all" command: the Data table, then the EEPROM table with the
 * profile's row list: the 2U list for the 7 family and Q, the workstation list
 * for 9. An empty position reads "no hardware detected". The reference rows'
 * locations and values are not recorded.
 */
static void test_chimera_serial_all(void)
{
    static const char *const ws_rows[] = {
        "INTERFACE   no hardware detected",
        "IO9         no hardware detected",
        "ODYSSEY     no hardware detected",
        "SNOWBALL    no hardware detected",
        "NODE        IP59_4CPU       ",
        "IO DGHTR    no hardware detected",
    };
    static const char *const u2_rows[] = {
        "INTERFACE   no hardware detected",
        "IO9         no hardware detected",
        "ODYSSEY     no hardware detected",
        "RISER       no hardware detected",
        "NODE        IP59_4CPU       ",
        "SNOWBALL    no hardware detected",
        "PS 1        no hardware detected",
        "PS 2        no hardware detected",
    };
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), "");
    g_autofree char *reply = NULL;
    g_auto(GStrv) lines = NULL;

    reply = env_run(fd, "serial all");
    lines = g_strsplit(reply, "\r\n", -1);
    g_assert_cmpstr(lines[0], ==,
                    "Data                            Location      Value");
    g_assert_cmpstr(lines[1], ==,
                    "------------------------------  ------------  --------");
    g_assert_cmpstr(lines[2], ==,
                    "Local System Serial Number      NVRAM         SZ900213");
    g_assert_cmpstr(lines[3], ==,
                    "Reference System Serial Number  NVRAM         not set");
    g_assert_cmpstr(lines[4], ==,
                    "Local Brick Serial Number       EEPROM        XQ4471");
    g_assert_cmpstr(lines[5], ==,
                    "Reference Brick Serial Number   NVRAM         not set");
    g_assert_cmpstr(lines[6], ==, "");
    g_assert_cmpstr(lines[7], ==, "");
    g_assert_cmpstr(lines[8], ==,
                    "EEPROM      Product Name    Serial         "
                    "Part Number           Rev  T/W    ");
    g_assert_cmpstr(lines[9], ==,
                    "----------  --------------  -------------  "
                    "--------------------  ---  ------ ");
    for (unsigned i = 0; i < G_N_ELEMENTS(ws_rows); i++) {
        g_assert_true(g_str_has_prefix(lines[10 + i], ws_rows[i]));
    }
    g_assert_nonnull(strstr(lines[14], "030-1989-003"));
    qtest_quit(s);
    close(fd);

    s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_free(reply);
    g_strfreev(lines);
    reply = env_run(fd, "serial all");
    lines = g_strsplit(reply, "\r\n", -1);
    for (unsigned i = 0; i < G_N_ELEMENTS(u2_rows); i++) {
        g_assert_true(g_str_has_prefix(lines[10 + i], u2_rows[i]));
    }
    qtest_quit(s);
    close(fd);
}

/*
 * A row's state is Disabled when monitoring is off.
 */
static void test_env_disabled_rows(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("55", "IP59_4CPU"), "");
    g_autofree char *text = NULL;

    g_free(env_run(fd, "env off"));
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "          1.8V   Disabled  10%"));
    g_assert_null(strstr(text, "Enabled"));
    g_assert_nonnull(strstr(text, "FAN  0  EXHST 1   Disabled "));
    g_assert_nonnull(strstr(text, " 0 INTERFACE 0      Disabled   "));
    qtest_quit(s);
    close(fd);
}

/*
 * With no serials configured, "serial" prints "(null)", the C library's
 * text for a null string (inferred), and "serial all" prints "not set".
 */
static void test_chimera_serial_unset(void)
{
    int fd;
    QTestState *s = console_start(&fd,
        ",brick-type-code=57,irouter-compat=on,node-board-name=IP59_4CPU,"
        "node-board-part=030-1989-003,node-board-revision=-C,"
        "auto-power=off", RTC);
    g_autofree char *reply = NULL;
    g_auto(GStrv) lines = NULL;

    reply = env_run(fd, "serial");
    g_assert_cmpstr(reply, ==,
                    "BSN: (null)    SSN: (null)    "
                    "Time: 09/07/2026 00:00:00 GMT\r\n");
    g_free(reply);
    reply = env_run(fd, "serial all");
    lines = g_strsplit(reply, "\r\n", -1);
    g_assert_cmpstr(lines[2], ==,
                    "Local System Serial Number      NVRAM         not set");
    g_assert_cmpstr(lines[4], ==,
                    "Local Brick Serial Number       EEPROM        not set");
    qtest_quit(s);
    close(fd);
}

/* Runs one line from the powered node's console and returns its output. */
static char *env_run_powered(int fd, const char *line)
{
    g_autofree char *input = g_strdup_printf("\024%s\r", line);

    console_send(fd, input);
    console_expect(fd, ESCAPE);
    return console_read_until(fd, RETURN_CPU0);
}

static unsigned count_of(const char *haystack, const char *needle)
{
    unsigned n = 0;

    for (const char *p = strstr(haystack, needle); p;
         p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

/*
 * Limits: high altitude lowers every sensor except the fixed on-node row of
 * the workstation (type 9). On types 7 and Q the BEDROCK sensor is an ordinary
 * row, so it drops too. The node is powered so that the BEDROCK row prints;
 * the documentation of altitude is ambiguous for 7 and Q, and this pins the
 * reading.
 */
static void test_env_altitude_powered(void)
{
    static const struct {
        const char *code;
        const char *ordinary;
        unsigned ordinary_rows;
        const char *bedrock;
        unsigned bedrock_rows;
    } cases[] = {
        { "57", "[Autofan Control]    71C/159F", 6,
          "[Autofan Control]    85C/185F", 1 },
        { "81", "[Autofan Control]    70C/158F", 7, "", 0 },
        { "55", "28C/ 82F   44C/111F   50C/122F", 6, "", 0 },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *props = g_strdup_printf(
            ",brick-type-code=%s,irouter-compat=on,node-board-name=IP59_4CPU,"
            "node-board-part=030-1989-003,node-board-revision=-C",
            cases[i].code);
        g_autofree char *text = NULL;
        int fd;
        QTestState *s = console_start(&fd, props, "");

        console_expect(fd, POWERING ENTER_CPU0);
        g_free(env_run_powered(fd, "env altitude high"));
        text = env_run_powered(fd, "env");
        g_assert_null(strstr(text, "Not currently available"));
        g_assert_cmpuint(count_of(text, cases[i].ordinary), ==,
                         cases[i].ordinary_rows);
        if (cases[i].bedrock_rows) {
            g_assert_cmpuint(count_of(text, cases[i].bedrock), ==,
                             cases[i].bedrock_rows);
        }
        qtest_quit(s);
        close(fd);
    }
}

/*
 * The "power" command: the supply table of env with an on/off state from the
 * enable bit or NC, voltages from the same readings and a margin name and
 * value or N/A. Margin value 0 is the model's choice. The 2U list is checked
 * on a powered module and the workstation list unpowered.
 */
static void test_chimera_power(void)
{
    int fd;
    QTestState *s = console_start(&fd, ",brick-type-code=55,irouter-compat=on,"
                                  "node-board-name=IP59_4CPU,"
                                  "node-board-part=030-1989-003,"
                                  "node-board-revision=-C", "");
    g_autofree char *text = NULL;

    console_expect(fd, POWERING ENTER_CPU0);
    text = env_run_powered(fd, "power");
    g_assert_true(g_str_has_prefix(text,
        "Supply          State Voltage    Margin  Value\r\n"));
    g_assert_nonnull(strstr(text,
        "          1.8V     on    1.777V  default     0\r\n"));
    g_assert_nonnull(strstr(text,
        "           12V     on   12.063V      N/A\r\n"));
    g_assert_nonnull(strstr(text,
        "          3.3V     NC    3.337V  default     0\r\n"));
    g_assert_nonnull(strstr(text,
        "        12V IO     NC   12.063V      N/A\r\n"));
    g_assert_nonnull(strstr(text,
        "      PCI 2.5V     on    2.496V  default     0\r\n"));
    g_assert_nonnull(strstr(text,
        "  XIO 12V BIAS     <not present>\r\n"));
    g_assert_nonnull(strstr(text,
        "     IP59 VCPU     on    1.269V  default     0\r\n"));
    /* The node board's 12V is in the NC group, unlike the module's 12V. */
    g_assert_nonnull(strstr(text,
        "      IP59 12V     NC   11.875V      N/A\r\n"));
    qtest_quit(s);
    close(fd);

    s = console_start(&fd, CHIMERA_PROPS("57", "IP59_4CPU"), "");
    text = NULL;
    {
        g_autofree char *reply = env_run(fd, "power");

        g_assert_nonnull(strstr(reply,
            "          1.8V    off    0.000V  default     0\r\n"));
        g_assert_nonnull(strstr(reply,
            "        12V #2     NC    0.000V      N/A\r\n"));
        g_assert_nonnull(strstr(reply,
            "          2.5V    off    0.000V  default     0\r\n"));
        g_assert_nonnull(strstr(reply,
            "            5V     NC    0.000V      N/A\r\n"));
        g_assert_nonnull(strstr(reply,
            "      IP59 12V     NC    0.000V      N/A\r\n"));
    }
    qtest_quit(s);
    close(fd);
}

/*
 * "env on" sets monitoring and also clears temperature-off and monitor-only.
 * It does not clear "env power off" (power mode 1).
 */
static void test_env_on_clears(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("55", "IP59_4CPU"), "");
    g_autofree char *text = NULL;

    g_free(env_run(fd, "env temp off"));
    g_free(env_run(fd, "env on"));
    text = env_run(fd, "env");
    g_assert_null(strstr(text, "Disabled   Disabled"));
    g_assert_nonnull(strstr(text, "31C/ 87F   48C/118F   55C/131F"));
    g_free(env_run(fd, "env power monitor"));
    g_free(env_run(fd, "env on"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_null(strstr(text, "MONITOR-ONLY"));
    g_free(env_run(fd, "env power off"));
    g_free(env_run(fd, "env on"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "          1.8V   Disabled  10%"));
    qtest_quit(s);
    close(fd);
}

/* IP53 and IP59 do not read the same; VCPU differs. */
static void test_chimera_vcpu_differs(void)
{
    g_autofree char *rows[2] = { NULL, NULL };
    static const char *const boards[] = { "IP53_4CPU", "IP59_4CPU" };

    for (unsigned i = 0; i < 2; i++) {
        g_autofree char *props = g_strdup_printf(
            ",brick-type-code=55,irouter-compat=on,node-board-name=%s,"
            "node-board-part=030-1989-003,node-board-revision=-C", boards[i]);
        g_autofree char *text = NULL;
        const char *vcpu;
        int fd;
        QTestState *s = console_start(&fd, props, "");

        console_expect(fd, POWERING ENTER_CPU0);
        text = env_run_powered(fd, "power");
        vcpu = strstr(text, "VCPU");
        g_assert_nonnull(vcpu);
        rows[i] = g_strndup(vcpu, strchr(vcpu, '\n') - vcpu);
        qtest_quit(s);
        close(fd);
    }
    g_assert_cmpstr(rows[0], !=, rows[1]);
}

/*
 * "env power off": the power-monitoring setting clears the state of every
 * supply row, which then read Disabled; fans and temperatures are untouched.
 */
static void test_env_power_off_rows(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    unsigned disabled = 0;

    g_free(env_run(fd, "env power off"));
    text = env_run(fd, "env");
    lines = g_strsplit(text, "\r\n", -1);
    for (char **l = lines;
         *l && !g_str_has_prefix(*l, "Description     "); l++) {
        if (strstr(*l, "% ")) {
            g_assert_nonnull(strstr(*l, "Disabled"));
            disabled++;
        }
    }
    g_assert_cmpuint(disabled, ==, 21);
    g_assert_nonnull(strstr(text, "FAN  0  EXHST 1   Wait Pwr"));
    qtest_quit(s);
    close(fd);
}

/*
 * Limits: custom limits from the five-value form replace the defaults of every
 * sensor on 7 and Q, including BEDROCK; the workstation's fixed on-node row
 * keeps its own. Autofan running wins over "env temp off". High altitude on Q
 * gives 67/67/67 for the full form.
 */
static void test_env_custom_limits(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *text = NULL;

    g_free(env_run(fd, "fan auto off"));
    g_free(env_run(fd, "env test 40 45 50 55 35"));
    text = env_run(fd, "env");
    g_assert_cmpuint(count_of(text, "40C/104F   45C/113F   50C/122F"), ==, 6);
    g_free(env_run(fd, "env altitude high"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_cmpuint(count_of(text, "37C/ 98F   41C/105F   45C/113F"), ==, 6);
    g_free(env_run(fd, "env test 70 71 72 75 70"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_cmpuint(count_of(text, "67C/152F   67C/152F   67C/152F"), ==, 6);
    qtest_quit(s);
    close(fd);

    s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_free(env_run(fd, "env temp off"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_cmpuint(count_of(text, "[Autofan Control]"), ==, 6);
    g_assert_null(strstr(text, "Disabled   Disabled"));
    qtest_quit(s);
    close(fd);
}

/*
 * The partition setting prints "?" from 255 up and the number below. A
 * stored 255 or more is replaced by 0 at start-up, so those two are set at
 * run time, which the console applies at once (l1-brick-profiles.rst).
 */
static void test_chimera_brick_partition(void)
{
    static const struct {
        const char *partition;
        const char *text;
    } cases[] = { { "7", "7" }, { "254", "254" }, { "255", "?" },
                  { "300", "?" } };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        bool set_later = atoi(cases[i].partition) >= 255;
        g_autofree char *props = g_strdup_printf(
            ",brick-type-code=55,irouter-compat=on,partition=%s,"
            "auto-power=off", set_later ? "0" : cases[i].partition);
        g_autofree char *expected = g_strdup_printf(
            "rack: 001, slot: 01, partition: %s, type: Chimera Server "
            "[2MB flash], serial:(null), source: EEPROM\r\n", cases[i].text);
        g_autofree char *reply = NULL;
        int fd;
        QTestState *s = console_start(&fd, props, "");

        if (set_later) {
            g_autofree char *set = g_strdup_printf("brick partition %s",
                                                   cases[i].partition);

            g_free(env_run(fd, set));
        }
        reply = env_run(fd, "brick");
        g_assert_cmpstr(reply, ==, expected);
        qtest_quit(s);
        close(fd);
    }
}

/*
 * A system reset is a node reset, which the controller survives: its
 * display and log are kept (see the lifecycle test), and so are the env and
 * fan settings, including the RAM-only ones. Only a controller start
 * (reboot_l1, or the controller's own device reset, which runs the same
 * start-up path) drops the RAM-only ones; the restart test covers that.
 * The controller's own device reset is not reachable from a qtest on this
 * machine, since a system reset does not reset the controller.
 */
static void test_env_node_reset_keeps(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_autofree char *reply = NULL;

    g_free(env_run(fd, "env altitude high"));
    g_free(env_run(fd, "fan auto off"));
    g_free(env_run(fd, "env messages faultsonly"));
    g_free(env_run(fd, "fan speed high"));
    g_free(env_run(fd, "fan off"));
    qtest_system_reset(s);
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "Automatic fan control is disabled"));
    reply = env_run(fd, "env messages");
    g_assert_cmpstr(reply, ==, "only environmental faults visible.\r\n");
    g_free(reply);
    reply = env_run(fd, "fan");
    g_assert_true(g_str_has_prefix(reply, "fan(s) are off.\r\n"));
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_true(g_str_has_prefix(reply, "fan 0 EXHST 1  speed: 0\r\n"));
    qtest_quit(s);
    close(fd);
}

/*
 * The N0 fans' drive range is 0 to 31 (the help text of the per-fan form);
 * the other channels take 0 to 255.
 */
static void test_fan_speed_ranges(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *reply = NULL;

    reply = env_run(fd, "fan speed 5 32");
    g_assert_cmpstr(reply, ==, "ERROR: command not found.\r\n");
    g_free(reply);
    reply = env_run(fd, "fan speed 5 31");
    g_assert_cmpstr(reply, ==, "");
    g_free(reply);
    reply = env_run(fd, "fan speed 1 255");
    g_assert_cmpstr(reply, ==, "");
    g_free(reply);
    reply = env_run(fd, "fan speed 1 256");
    g_assert_cmpstr(reply, ==, "ERROR: command not found.\r\n");
    qtest_quit(s);
    close(fd);
}

/*
 * What survives a controller restart is inferred: monitoring, temperature
 * checking, altitude and the power-monitoring mode are kept; the message
 * filter, fan auto off, custom limits and written fan levels are RAM-only and
 * lost. This fixes that chosen behaviour.
 */
static void test_env_restart_resets(void)
{
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_autofree char *reply = NULL;

    g_free(env_run(fd, "env altitude high"));
    g_free(env_run(fd, "env power monitor"));
    g_free(env_run(fd, "fan auto off"));
    g_free(env_run(fd, "env messages faultsonly"));
    g_free(env_run(fd, "env test 40 45 50 55 35"));
    g_free(env_run(fd, "fan speed high"));
    console_send(fd, "reboot_l1\r");
    console_send(fd, "\r");
    g_free(console_read_until(fd, PROMPT));
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_RUNNING "\r\n" ENV_MONITOR_ONLY));
    g_assert_null(strstr(text, "Automatic fan control"));
    g_assert_null(strstr(text, "40C/"));
    g_assert_nonnull(strstr(text, "[Autofan Control]    70C/158F"));
    reply = env_run(fd, "env messages");
    g_assert_cmpstr(reply, ==, "all environmental events visible.\r\n");
    g_free(reply);
    reply = env_run(fd, "fan speed");
    g_assert_true(g_str_has_prefix(reply, "fan 0 EXHST 1  speed: 210\r\n"));
    g_free(env_run(fd, "env off"));
    g_free(env_run(fd, "env temp off"));
    console_send(fd, "reboot_l1\r");
    console_send(fd, "\r");
    g_free(console_read_until(fd, PROMPT));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_true(g_str_has_prefix(text, ENV_DISABLED ENV_FAILSAFES));
    qtest_quit(s);
    close(fd);
}

/*
 * The rack-mounted workstation's rows as a real module prints them, written
 * out here and not taken from the model's tables: its fans and their warning
 * RPM, the fault limit of every temperature, and the zones' names, sensors and
 * fan indexes. Readings, targets and percentages are model values and are not
 * checked here.
 */
static void test_env_q_captured_rows(void)
{
    static const char *const fans[] = {
        "FAN  0  EXHST 1   Wait Pwr         1980 ",
        "FAN  1       PS   Wait Pwr         3200 ",
        "FAN  2    PCI 1   Wait Pwr         1980 ",
        "FAN  3    PCI 2   Wait Pwr         1980 ",
        "FAN  4      ODY   Wait Pwr         1679 ",
        "FAN  5  N0 LEFT   Wait Pwr         1980 ",
        "FAN  6  N0 CNTR   Wait Pwr         1980 ",
        "FAN  7 N0 RIGHT   Wait Pwr         1980 ",
    };
    static const char *const zones[] = {
        "^NODE +Wait Pwr +0,1,2,5,6 +47C/116F +\\d+C/ *\\d+F +0 +\\d+%/ *18%$",
        "^PS +Wait Pwr +0,1,2,5,6 +47C/116F +\\d+C/ *\\d+F +1 +\\d+%/ *55%$",
        "^PCI +Wait Pwr +3 +45C/113F +\\d+C/ *\\d+F +2,3 +\\d+%/ *55%$",
        "^ODY +Wait Pwr +4 +48C/118F +\\d+C/ *\\d+F +4 +\\d+%/ *55%$",
    };
    int fd;
    QTestState *s = console_start(&fd, CHIMERA_PROPS("81", "IP59_4CPU"), "");
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;

    text = env_run(fd, "env");
    for (unsigned i = 0; i < G_N_ELEMENTS(fans); i++) {
        g_assert_nonnull(strstr(text, fans[i]));
    }
    g_assert_nonnull(strstr(text, "75C/167F"));
    g_assert_null(strstr(text, "76C/"));
    /* The zone format is %-10s %8s  %12s: exact rows. */
    g_assert_nonnull(strstr(text, "\r\nNODE       Wait Pwr     0,1,2,5,6  "
                                  "47C/116F  41C/105F          0   "
                                  "18%/ 18%\r\n"));
    g_free(env_run(fd, "env off"));
    g_free(text);
    text = env_run(fd, "env");
    g_assert_nonnull(strstr(text, "\r\nODY        Disabled             4  "
                                  "48C/118F  45C/113F          4   "
                                  "55%/ 55%\r\n"));
    g_assert_nonnull(strstr(text, "\r\nPCI        Disabled             3  "
                                  "45C/113F  41C/105F        2,3   "
                                  "55%/ 55%\r\n"));
    g_free(text);
    lines = NULL;
    g_free(env_run(fd, "env on"));
    text = env_run(fd, "env");
    lines = g_strsplit(text, "\r\n", -1);
    for (unsigned i = 0; i < G_N_ELEMENTS(zones); i++) {
        bool found = false;

        for (char **l = lines; *l; l++) {
            found |= g_regex_match_simple(zones[i], *l, 0, 0);
        }
        g_assert_true(found);
    }
    qtest_quit(s);
    close(fd);
}

/* Everything the "env" report does not model stays an unknown command. */
static void test_env_unmodelled(void)
{
    static const EnvCase unnamed_board = {
        "57", "IP45_4CPU", "030-1707-003", "-G", NULL
    };
    static const EnvCase blade = {
        "56", "IP59_4CPU", "030-1989-003", "-C", NULL
    };
    static const EnvCase short_name = {
        "57", "IP5", "030-1989-003", "-C", NULL
    };
    static const EnvCase modelled = {
        "57", "IP59_4CPU", "030-1989-003", "-C", NULL
    };
    const EnvCase *cases[] = { &unnamed_board, &blade, &short_name };
    int fd;
    QTestState *s;

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        env_start(&fd, &s, cases[i], ",auto-power=off");
        console_send(fd, "env\r");
        console_expect(fd, "ERROR: command not found.\r\n" PROMPT);
        qtest_quit(s);
        close(fd);
    }
    /* A brick with no node board name, and a brick that is not Chimera. */
    s = console_start(&fd, ",brick-type-code=57,auto-power=off", "");
    console_send(fd, "env\r");
    console_expect(fd, "ERROR: command not found.\r\n" PROMPT);
    qtest_quit(s);
    close(fd);
    s = console_start(&fd, ",auto-power=off", "");
    console_send(fd, "env\r");
    console_expect(fd, "ERROR: command not found.\r\n" PROMPT);
    qtest_quit(s);
    close(fd);
    /* The arguments of "env" are not modelled. */
    env_start(&fd, &s, &modelled, ",auto-power=off");
    console_send(fd, "env limits\r");
    console_expect(fd, "ERROR: command not found.\r\n" PROMPT);
    qtest_quit(s);
    close(fd);
}

static void test_power(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "-no-shutdown " RTC);

    console_expect(fd, POWERING ENTER_CPU0);
    assert_display(s, "Powered Up");
    console_send(fd, "\024power check\r");
    console_expect(fd, ESCAPE "power appears on\r\n" RETURN_CPU0);
    console_send(fd, "\024power up\r");
    console_expect(fd, ESCAPE "Power is already on\r\n" RETURN_CPU0);
    /* An Origin 300 never defers: the first power-off request acts. */
    console_send(fd, "\024power down\r");
    console_expect(fd, ESCAPE PROMPT);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    /* A machine that never ran stays in prelaunch; a running one stops. */
    g_assert_cmpstr(status(s), !=, "running");
    assert_display(s, "Powered Down");
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "power down (COMMAND)\r\n" PROMPT);
    console_send(fd, "power check\r");
    console_expect(fd, "power appears off\r\n" PROMPT);
    console_send(fd, "power up\r");
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    wait_running(s);
    assert_display(s, "Powered Up");
    qtest_quit(s);
    close(fd);
}

static void test_poweroff(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "-no-shutdown " RTC);
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 3, 0, 0, 1,
                                1, '*', ' ', 'p', 'w', 'r', ' ', 'd', 0 };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    send_frame(s, request, sizeof(request), false);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    assert_display(s, "Powered Down");
    console_send(fd, "\024power check\r");
    console_expect(fd, ESCAPE "power appears off\r\n" PROMPT);
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "power down (COMMAND)\r\n" PROMPT);
    qtest_quit(s);
    close(fd);
}

static void test_node_reset(void)
{
    int fd;
    QTestState *s = console_start(&fd,
        ",cpu-context-present=true,cpu-mode-word=0x569cad85,"
        "cpu-clock-hz=700000000,hub-clock-hz=200000000,"
        "node-board-name=IP53_4CPU,node-board-part=030-1868-001,"
        "node-board-revision=-C", RTC);
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    uint8_t reply[160];

    console_expect(fd, POWERING ENTER_CPU0);
    assert_cpu_context_record(s, 0x569cad85, 700, 200, "IP53_4CPU",
                              "030-1868-001", "-C", reply, sizeof(reply));
    qtest_irq_intercept_out_named(s, L1, "node-reset");
    send_frame(s, request, sizeof(request), false);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
    qtest_writeq(s, BASE + 0x18, 3);
    console_send(fd, "\024reset\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 1);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    g_assert_cmphex(qtest_readq(s, BASE + 0x18), ==, 0);
    assert_cpu_context_record(s, 0x569cad85, 700, 200, "IP53_4CPU",
                              "030-1868-001", "-C", reply, sizeof(reply));
    assert_display(s, "Reset done");
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "reset (COMMAND)\r\n" RETURN_CPU0);
    qtest_quit(s);
    close(fd);
}

static void test_signals_off(void)
{
    int fd;
    QTestState *s = console_start(&fd, ",auto-power=off", RTC);

    qtest_irq_intercept_out_named(s, L1, "nmi");
    console_send(fd, "nmi\r");
    console_expect(fd, PROMPT);
    console_send(fd, "softreset\r");
    console_expect(fd, PROMPT);
    console_send(fd, "reset\r");
    console_expect(fd, PROMPT);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 0);
    assert_display(s, "L1 running");
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n" PROMPT);
    /* A console-task request with the node off gets the warning reply. */
    {
        const uint8_t console_in[] = { 0x10, 0x0f, 0xff, 0xf0, 5, 0, 0, 1,
                                       0, 0, 0, 0, 0x41 };
        const char *warning = "WARNING: power on " ID " appears off!";
        uint8_t reply[131];

        send_frame(s, console_in, sizeof(console_in), false);
        g_assert_cmpuint(receive(s, reply), ==, 7 + strlen(warning) + 1);
        g_assert_cmphex(reply[4], ==, 0xff);
        g_assert_cmphex(reply[5], ==, 1);
        g_assert_cmpstr((char *)reply + 7, ==, warning);
    }
    qtest_quit(s);
    close(fd);
}

static void test_node_power_line(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "-no-shutdown " RTC);
    uint8_t select[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x02, 1,
                         0, 0, 0, 0, 4 };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    qtest_irq_intercept_out_named(s, L1, "node-power");
    send_frame(s, select, sizeof(select), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    /* An Origin 300 never defers: the first power-off request acts. */
    console_send(fd, "\024power down\r");
    console_expect(fd, ESCAPE PROMPT);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    g_assert_false(qtest_get_irq(s, 0));
    console_send(fd, "power up\r");
    /* The selection returns to CPU 0 with the power. */
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    g_assert_true(qtest_get_irq(s, 0));
    wait_running(s);
    qtest_quit(s);
    close(fd);
}

static void test_signals(void)
{
    static const struct {
        const char *command, *line, *display, *log;
    } cases[] = {
        { "softreset", "soft-reset", "Sft rst done", "soft reset (COMMAND)" },
        { "nmi", "nmi", "NMI done", "NMI (COMMAND)" },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        int fd;
        QTestState *s = console_start(&fd, "", RTC);
        g_autofree char *command = g_strdup_printf("\024%s\r",
                                                   cases[i].command);
        g_autofree char *log = g_strdup_printf(
            ESCAPE STAMP "L1 booting\r\n" STAMP "auto power up initiated\r\n"
            STAMP "power up (COMMAND)\r\n" STAMP "%s\r\n" RETURN_CPU0,
            cases[i].log);

        console_expect(fd, POWERING ENTER_CPU0);
        qtest_irq_intercept_out_named(s, L1, cases[i].line);
        console_send(fd, command);
        console_expect(fd, ESCAPE RETURN_CPU0);
        g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 1);
        g_assert_false(qtest_get_irq(s, 0));
        assert_display(s, cases[i].display);
        console_send(fd, "\024log\r");
        console_expect(fd, log);
        qtest_quit(s);
        close(fd);
    }
}

static void test_reboot_l1(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", RTC);

    console_expect(fd, POWERING ENTER_CPU0);
    console_send(fd, "\024brick slot 02\r");
    console_expect(fd, ESCAPE "brick slot set to 02 "
                       "(takes effect on next L1 reboot/power cycle)\r\n"
                       RETURN_CPU0);
    console_send(fd, "\024brick slot 40\r");
    console_expect(fd, ESCAPE "Invalid slot specified.  "
                       "Valid slot numbers are 1-39.\r\n" RETURN_CPU0);
    console_send(fd, "\024reboot_l1\r");
    console_expect(fd, ESCAPE);
    console_send(fd, "\r");
    console_expect(fd, "001c02-L1> ");
    g_assert_cmpstr(status(s), ==, "prelaunch");
    console_send(fd, "display\r");
    console_expect(fd, "revision: 2.0\r\n"
                       "line 1: \"001c02     /\"\r\n"
                       "line 2: \"L1 running  \"\r\n"
                       "leds:  PWR=on    SERVICE=off     FAULT=off\r\n"
                       "001c02-L1> ");
    console_send(fd, "power check\r");
    console_expect(fd, "power appears on\r\n001c02-L1> ");
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "L1 booting\r\n" "001c02-L1> ");
    console_send(fd, "\004");
    console_expect(fd, "entering console mode  001c02 CPU0, "
                       "<CTRL_T> to escape to L1\r\n");
    qtest_quit(s);
    close(fd);

    /*
     * An event subchannel of 4 or more is non-volatile; a lower one is not.
     */
    for (unsigned subchannel = 1; subchannel <= 23; subchannel += 22) {
        uint8_t events[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x07, 1,
                             0, 0, 0, 0, subchannel };
        uint8_t reply[131];
        g_autoptr(QDict) result = NULL;

        s = console_start(&fd, "", "");
        console_expect(fd, POWERING ENTER_CPU0);
        send_frame(s, events, sizeof(events), false);
        g_assert_cmpuint(receive(s, reply), ==, 6);
        console_send(fd, "\024reboot_l1\r");
        console_expect(fd, ESCAPE);
        console_send(fd, "\r");
        console_expect(fd, PROMPT);
        result = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                              "{'path':%s,'property':'event-subchannel'}}", L1);
        g_assert_cmpint(qdict_get_int(result, "return"), ==,
                        subchannel >= 4 ? subchannel : 0);
        qtest_quit(s);
        close(fd);
    }
}

static void test_selection(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "");
    uint8_t select[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x02, 1,
                         0, 0, 0, 0, 4 };
    const uint8_t volunteer[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x03 };
    const uint8_t events[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x07, 1,
                               0, 0, 0, 0, 23 };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    console_send(fd, "\024select\r");
    console_expect(fd, ESCAPE "console input: " ID " CPU0\r\n"
                       "console output: not filtered.\r\n" RETURN_CPU0);
    send_frame(s, select, sizeof(select), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    console_send(fd, "x");
    console_frame(s, reply, 2);
    g_assert_cmphex(reply[0], ==, 4);
    console_send(fd, "\024select\r");
    console_expect(fd, ESCAPE "console input: " ID " console\r\n"
                       "console output: not filtered.\r\n"
                       "returning to console mode  " ID " console, "
                       "<CTRL_T> to escape to L1\r\n");
    send_frame(s, volunteer, sizeof(volunteer), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    send_frame(s, events, sizeof(events), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    console_send(fd, "\024select subchannel 1\r");
    console_expect(fd, ESCAPE "returning to console mode  " ID " CPU1, "
                       "<CTRL_T> to escape to L1\r\n");
    console_send(fd, "\024select subchannel 9\r");
    console_expect(fd, ESCAPE "ERROR: bad subchanel selection.\r\n"
                       "returning to console mode  " ID " CPU1, "
                       "<CTRL_T> to escape to L1\r\n");
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 0);
    qtest_quit(s);
    close(fd);
}

static void test_lifecycle_persistence(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", RTC);
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    console_send(fd, "\024display 2 kept\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    send_frame(s, request, sizeof(request), false);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
    /* A node reset clears the window and nothing the controller keeps. */
    qtest_system_reset(s);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    assert_display(s, "kept");
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n" RETURN_CPU0);
    send_frame(s, request, sizeof(request), false);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    qtest_quit(s);
    close(fd);
}

static void test_lifecycle_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-lifecycle-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    int from_fd, to_fd;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = console_start(&from_fd, "", RTC);
    to = console_start(&to_fd, ",auto-power=off", "-incoming defer " RTC);
    console_expect(from_fd, POWERING ENTER_CPU0);
    console_send(from_fd, "\024brick slot 02\r");
    console_expect(from_fd, ESCAPE "brick slot set to 02 "
                            "(takes effect on next L1 reboot/power cycle)\r\n"
                            RETURN_CPU0);
    console_send(from_fd, "\024display 2 moved\r");
    console_expect(from_fd, ESCAPE RETURN_CPU0);
    {
        uint8_t args[5], reply[131];

        integer(args, 0x1234);
        g_assert_cmpuint(general(from, 0x1001, args, 5, 1, reply), ==, 6);
        integer(args, 5);
        g_assert_cmpuint(general(from, 0x1006, args, 5, 1, reply), ==, 6);
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    assert_display(to, "moved");
    {
        uint8_t reply[131];

        g_assert_cmpuint(general(to, 0x0001, NULL, 0, 0, reply), ==, 11);
        g_assert_cmphex(reply[9], ==, 0x12);
        g_assert_cmphex(reply[10], ==, 0x34);
        g_assert_cmpuint(general(to, 0x0009, NULL, 0, 0, reply), ==, 11);
        g_assert_cmphex(reply[10], ==, 5);
    }
    console_send(to_fd, "\024log\r");
    console_expect(to_fd, ESCAPE STAMP "L1 booting\r\n"
                          STAMP "auto power up initiated\r\n"
                          STAMP "power up (COMMAND)\r\n" RETURN_CPU0);
    console_send(to_fd, "\024reboot_l1\r");
    console_expect(to_fd, ESCAPE);
    console_send(to_fd, "\r");
    console_expect(to_fd, "001c02-L1> ");
    qtest_quit(from);
    qtest_quit(to);
    close(from_fd);
    close(to_fd);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void set_destination(uint8_t *request, uint32_t address)
{
    request[1] = address >> 24;
    request[2] = address >> 16;
    request[3] = address >> 8;
    request[4] = address;
}

static void assert_display(QTestState *s, const char *expected)
{
    g_autoptr(QDict) result = qtest_qmp(s,
        "{'execute':'qom-get','arguments':"
        "{'path':%s,'property':'display-line-2'}}", L1);
    g_assert_cmpstr(qdict_get_str(result, "return"), ==, expected);
}

static void expect_router_error(QTestState *s, uint8_t subchannel)
{
    const uint8_t expected[] = { 0x20 | subchannel, 0xff, 0xff, 0xff, 0xff,
                                 0, 0, 0, 8 };
    uint8_t reply[131];

    g_assert_cmpuint(receive(s, reply), ==, sizeof(expected));
    g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
}

static void expect_identity(QTestState *s, uint8_t subchannel,
                            uint16_t packed)
{
    const uint8_t expected[] = { 0x20 | subchannel, 0, 0, 0, 0, 2,
                                 0, 0, 0, packed >> 8, packed, 0, 0, 0, 0,
                                 '4' };
    uint8_t reply[131];

    g_assert_cmpuint(receive(s, reply), ==, sizeof(expected));
    g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
}

/* One 20-bit key routes: the local identity or the all-local sentinel. */
static void test_route_forms(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
                               "-device sgi-l1,id=l1c,rack=7,bay=11" UART);
    uint8_t request[] = { 0x12, 0, 0, 0, 0, 0, 3 };
    const uint32_t local = 0x0ffff006, own = (7 << 18) | (11 << 12) | 6;
    const uint32_t local_forms[] = { local, own, local | (1 << 5),
                                     local | (1 << 11), own | (0x7f << 5) };
    const uint32_t foreign_forms[] = {
        (0x3ff << 18) | (11 << 12) | 6, (7 << 18) | (0x3f << 12) | 6,
        (8 << 18) | (11 << 12) | 6, (7 << 18) | (12 << 12) | 6,
        (1 << 28) | local, (2 << 28) | local, (3 << 28) | local,
        (4 << 28) | local, (5 << 28) | local, (6 << 28) | local,
        (7 << 28) | local, (8 << 28) | local, (0xf << 28) | own,
    };

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    for (unsigned i = 0; i < G_N_ELEMENTS(local_forms); i++) {
        set_destination(request, local_forms[i]);
        send_frame(s, request, sizeof(request), false);
        expect_identity(s, 18, 0x1cb);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(foreign_forms); i++) {
        set_destination(request, foreign_forms[i]);
        send_frame(s, request, sizeof(request), false);
        expect_router_error(s, 18);
    }
    /* Any subchannel carries a request and gets its reply on the same one. */
    request[0] = 0x00;
    set_destination(request, local);
    send_frame(s, request, sizeof(request), false);
    expect_identity(s, 0, 0x1cb);
    request[0] = 0x1f;
    send_frame(s, request, sizeof(request), false);
    expect_identity(s, 31, 0x1cb);
    qtest_quit(s);
}

static void text_request(uint8_t *request, size_t *n, uint16_t code,
                         const char *text)
{
    request[0] = 0x10;
    set_destination(request, 0x0ffff003);
    request[5] = code >> 8;
    request[6] = code;
    request[7] = 1;
    request[8] = 1;
    memcpy(request + 9, text, strlen(text) + 1);
    *n = 10 + strlen(text);
}

/*
 * Two chassis's L1s communicate over the NUMAlink cable's RS-422 pair. A
 * request for the peer's own rack and bay, or a type-3 attached-C-brick
 * request, is answered by the peer as itself on the requester's subchannel.
 * Either controller's network mode other than 422 leaves the link unusable
 * and the router error stands. "ctc" runs a command on the peer and prints
 * its brick id first.
 */
static void test_peer_pair(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
                               "-device sgi-l1,id=l1c,rack=1,bay=1" UART
                               " -device sgi-l1,id=l1d,rack=1,bay=2");
    uint8_t request[] = { 0x12, 0, 0, 0, 0, 0, 3 };
    const uint8_t command[] = { 0x11, 0x0f, 0xff, 0xf0, 3, 0, 0, 1,
                                1, 'c', 't', 'c', ' ', 'v', 'e', 'r', 0 };
    const char peer_id[] = "001c02:";
    uint8_t reply[131];
    size_t n;

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    /* Unlinked: a peer's address is foreign. */
    set_destination(request, (1 << 18) | (2 << 12) | 6);
    send_frame(s, request, sizeof(request), false);
    expect_router_error(s, 18);

    qtest_qmp_assert_success(s, "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'peer','value':'/machine/peripheral/l1d'}}",
        L1);
    qtest_qmp_assert_success(s, "{'execute':'qom-set','arguments':"
        "{'path':'/machine/peripheral/l1d','property':'peer','value':%s}}",
        L1);
    send_frame(s, request, sizeof(request), false);
    expect_identity(s, 18, 0x42);
    set_destination(request, 0x3ffff006);
    send_frame(s, request, sizeof(request), false);
    expect_identity(s, 18, 0x42);
    /* The requester's own address is still its own. */
    set_destination(request, 0x0ffff006);
    send_frame(s, request, sizeof(request), false);
    expect_identity(s, 18, 0x41);

    send_frame(s, command, sizeof(command), false);
    n = receive(s, reply);
    g_assert_cmpuint(n, >, 6 + sizeof(peer_id));
    g_assert_cmphex(reply[5], >=, 2);
    g_assert_cmphex(reply[6], ==, 1);
    g_assert_cmpmem(reply + 7, sizeof(peer_id), peer_id, sizeof(peer_id));

    qtest_quit(s);

    s = qtest_init("-M none -cpu R10000 -S "
                   "-device sgi-l1,id=l1c,rack=1,bay=1" UART
                   " -device sgi-l1,id=l1d,rack=1,bay=2,network-422=off");
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    qtest_qmp_assert_success(s, "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'peer','value':'/machine/peripheral/l1d'}}",
        L1);
    set_destination(request, 0x3ffff006);
    send_frame(s, request, sizeof(request), false);
    expect_router_error(s, 18);
    qtest_quit(s);
}

#define PEER "/machine/peripheral/l1d"

static void link_peers(QTestState *s)
{
    qtest_qmp_assert_success(s, "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'peer','value':%s}}", L1, PEER);
    qtest_qmp_assert_success(s, "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'peer','value':%s}}", PEER, L1);
}

static void assert_peer_display(QTestState *s, const char *expected)
{
    g_autoptr(QDict) result = qtest_qmp(s,
        "{'execute':'qom-get','arguments':"
        "{'path':%s,'property':'display-line-2'}}", PEER);
    g_assert_cmpstr(qdict_get_str(result, "return"), ==, expected);
}

/*
 * A broadcast power command reaches the peer only as up or down, and a
 * power-down reaches it once this chassis has gone down.
 */
static void test_peer_power(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "-no-shutdown " RTC
                                  " -device sgi-l1,id=l1d,rack=1,bay=2");

    console_expect(fd, POWERING ENTER_CPU0);
    link_peers(s);
    assert_peer_display(s, "Powered Up");
    console_send(fd, "\024* power check\r");
    console_expect(fd, ESCAPE "power appears on\r\n" RETURN_CPU0);
    assert_peer_display(s, "Powered Up");
    console_send(fd, "\024* power down\r");
    console_expect(fd, ESCAPE PROMPT);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    assert_display(s, "Powered Down");
    assert_peer_display(s, "Powered Down");
    qtest_quit(s);
    close(fd);
}

static char *peer_notice(QTestState *s, const char *path)
{
    g_autoptr(QDict) reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':"
        "{'path':%s,'property':'peer-power-notice'}}", path);

    g_assert_true(qdict_haskey(reply, "return"));
    return g_strdup(qdict_get_str(reply, "return"));
}

/*
 * A plain power up or power down publishes a power-state notice to the
 * cabled peer (established for the sender); a plain reset does not. What
 * the peer does with the notice is unknown, so it only records the last
 * one.
 */
static void test_peer_power_notice(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "-no-shutdown " RTC
                                  " -device sgi-l1,id=l1d,rack=1,bay=2");
    g_autofree char *notice = NULL;

    console_expect(fd, POWERING ENTER_CPU0);
    link_peers(s);
    g_assert_cmpstr(notice = peer_notice(s, PEER), ==, "none");
    g_free(notice);
    console_send(fd, "\024reset\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmpstr(notice = peer_notice(s, PEER), ==, "none");
    g_free(notice);
    console_send(fd, "\024power down\r");
    console_expect(fd, ESCAPE PROMPT);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    g_assert_cmpstr(notice = peer_notice(s, PEER), ==,
                    "#1 rack=1 bay=1 power=off");
    g_free(notice);
    /* The peer's own state is not the sender's. */
    assert_peer_display(s, "Powered Up");
    console_send(fd, "power up\r");
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmpstr(notice = peer_notice(s, PEER), ==,
                    "#2 rack=1 bay=1 power=on");
    g_free(notice);
    notice = peer_notice(s, L1);
    g_assert_cmpstr(notice, ==, "none");
    qtest_quit(s);
    close(fd);
}

/*
 * A command relayed to the peer with ctc cannot be relayed back: the peer
 * refuses a nested ctc and the requester's own collection survives, so a
 * later request still answers.
 */
static void test_peer_nested_ctc(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
                               "-device sgi-l1,id=l1c,rack=1,bay=1" UART
                               " -device sgi-l1,id=l1d,rack=1,bay=2");
    const uint8_t nested[] = { 0x30, 0xff, 0xff, 0xff, 0xff, 2,
                               1, '0', '0', '1', 'c', '0', '2', ':', 0,
                               1, 'I', 'N', 'F', 'O', ':', ' ', 'n', 'e',
                               's', 't', 'e', 'd', ' ', 'c', 't', 'c', ' ',
                               'i', 's', ' ', 'u', 'n', 's', 'u', 'p', 'p',
                               'o', 'r', 't', 'e', 'd', '.', '\n', 0 };
    uint8_t request[128], reply[131];
    size_t n;

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    link_peers(s);
    text_request(request, &n, 0, "ctc ctc version");
    send_frame(s, request, n, false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(nested));
    g_assert_cmpmem(reply, sizeof(nested), nested, sizeof(nested));
    text_request(request, &n, 0, "ctc version");
    send_frame(s, request, n, false);
    n = receive(s, reply);
    g_assert_cmphex(reply[0], ==, 0x30);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmpmem(reply + 7, 8, "001c02:", 8);
    qtest_quit(s);
}


static const char *qom_link_value(QTestState *s, const char *path,
                                  const char *property, char **keep)
{
    g_autoptr(QDict) result = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        path, property);

    *keep = g_strdup(qdict_get_str(result, "return"));
    return *keep;
}

static bool qom_set_refused(QTestState *s, const char *path,
                            const char *property, const char *value)
{
    g_autoptr(QDict) result = qtest_qmp(s,
        "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':%s,'value':%s}}", path, property, value);

    return qdict_haskey(result, "error");
}

/*
 * A controller has a second peer slot beside the first. It never holds the
 * controller itself or the first slot's controller, and an Origin 300
 * controller takes nothing in it: the slot is for the C-brick profile.
 */
static void test_io_peer_slot(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
                               "-device sgi-l1,id=l1c,rack=1,bay=1" UART
                               " -device sgi-l1,id=l1d,rack=1,bay=2"
                               " -device sgi-l1,id=l1e,rack=1,bay=3");
    g_autofree char *value = NULL;
    uint8_t request[] = { 0x12, 0, 0, 0, 0, 0, 3 };

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    link_peers(s);
    g_assert_true(qom_set_refused(s, L1, "io-peer", PEER));
    g_assert_true(qom_set_refused(s, L1, "io-peer", L1));
    g_assert_true(qom_set_refused(s, L1, "io-peer",
                                  "/machine/peripheral/l1e"));
    g_assert_cmpstr(qom_link_value(s, L1, "io-peer", &value), ==, "");
    g_assert_true(qom_set_refused(s, L1, "peer", L1));

    /* The first slot still routes as before. */
    set_destination(request, (1 << 18) | (2 << 12) | 6);
    send_frame(s, request, sizeof(request), false);
    expect_identity(s, 18, 0x42);
    qtest_quit(s);
}

/* The command interpreter runs any code's text and returns its lines. */
static void test_command_interpreter(void)
{
    QTestState *s = start();
    uint8_t request[128], reply[131];
    size_t n;
    const uint8_t version[] = { 0x30, 0, 0, 0, 0, 1, 1,
                                'L', '1', ' ', 'p', 'r', 'o', 't', 'o', 'c',
                                'o', 'l', ' ', 'r', 'e', 's', 'p', 'o', 'n',
                                'd', 'e', 'r', ';', ' ', 'f', 'i', 'r', 'm',
                                'w', 'a', 'r', 'e', ' ', 'r', 'e', 'v', 'i',
                                's', 'i', 'o', 'n', ' ', 'u', 'n', 'a', 'v',
                                'a', 'i', 'l', 'a', 'b', 'l', 'e', 0 };
    const uint8_t two_lines[] = { 0x30, 0, 0, 0, 0, 2,
                                  1, 'c', 'o', 'n', 's', 'o', 'l', 'e', ' ',
                                  'i', 'n', 'p', 'u', 't', ':', ' ', '0', '0',
                                  '1', 'c', '0', '1', ' ', 'C', 'P', 'U', '0',
                                  0,
                                  1, 'c', 'o', 'n', 's', 'o', 'l', 'e', ' ',
                                  'o', 'u', 't', 'p', 'u', 't', ':', ' ', 'n',
                                  'o', 't', ' ', 'f', 'i', 'l', 't', 'e', 'r',
                                  'e', 'd', '.', 0 };
    const uint8_t unknown[] = { 0x30, 0xff, 0xff, 0xff, 0xff, 1,
                                1, 'E', 'R', 'R', 'O', 'R', ':', ' ', 'c',
                                'o', 'm', 'm', 'a', 'n', 'd', ' ', 'n', 'o',
                                't', ' ', 'f', 'o', 'u', 'n', 'd', '.', 0 };

    text_request(request, &n, 0x1234, "version");
    send_frame(s, request, n, false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(version));
    g_assert_cmpmem(reply, sizeof(version), version, sizeof(version));
    text_request(request, &n, 0, "* select");
    send_frame(s, request, n, false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(two_lines));
    g_assert_cmpmem(reply, sizeof(two_lines), two_lines, sizeof(two_lines));
    text_request(request, &n, 0, "bogus");
    send_frame(s, request, n, false);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(unknown));
    g_assert_cmpmem(reply, sizeof(unknown), unknown, sizeof(unknown));
    /* Not one text argument: minus 100, a model choice. */
    request[7] = 0;
    send_frame(s, request, 8, false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    request[7] = 1;
    request[8] = 0;
    send_frame(s, request, 13, false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    /* The command ran only through the interpreter: no console text. */
    assert_display(s, "Powered Up");
    qtest_quit(s);
}


static void assert_expansion_idle(QTestState *s)
{
    g_autoptr(QDict) reset = NULL, shutdown = NULL, stop = NULL, resume = NULL;

    g_assert_cmpstr(status(s), ==, "prelaunch");
    reset = qtest_qmp_event_ref(s, "RESET");
    shutdown = qtest_qmp_event_ref(s, "SHUTDOWN");
    stop = qtest_qmp_event_ref(s, "STOP");
    resume = qtest_qmp_event_ref(s, "RESUME");
    g_assert_null(reset);
    g_assert_null(shutdown);
    g_assert_null(stop);
    g_assert_null(resume);
    assert_display(s, "L1 running");
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 0);
}

static bool reject_expansion_lifecycle_event(QTestState *s, const char *name,
                                             QDict *event, void *opaque)
{
    g_assert_cmpstr(name, !=, "RESET");
    g_assert_cmpstr(name, !=, "SHUTDOWN");
    g_assert_cmpstr(name, !=, "STOP");
    g_assert_cmpstr(name, !=, "RESUME");
    return false;
}

static void check_noncompute_lifecycle_refusal(const char *pin,
                                               const char *profile,
                                               uint8_t identity)
{
    int fd;
    g_autofree char *props = g_strdup_printf(",brick-type=%s", profile);
    QTestState *s = console_start(&fd, props, "");
    uint8_t reply[131], args[5], request[128];
    const unsigned codes[] = {
        0x1002, 0x1003, 0x100b, 0x100c,
        0x2001, 0x2005, 0x2006, 0x2007, 0x2008,
    };
    const char *commands[] = {
        "power up", "power down", "pwr u", "pwr d", "* pwr d",
        "reset", "rst", "* reset", "softreset", "softrst", "nmi",
        "select", "sel subchannel 1", "* power up", "* power down",
        "* pwr u", "* rst", "* softreset", "* softrst", "* nmi",
        "* select", "* sel subchannel 1",
    };
    const uint8_t unsupported[] = { 0x30, 0xff, 0xff, 0xff, 0x9b, 0 };
    const uint8_t no_processors[] = { 0x30, 0xff, 0xff, 0xff, 0x94, 0 };
    const char *label = !strcmp(profile, "pci-expansion") ?
                        "expansion" : profile;
    g_autofree char *message = g_strdup_printf(
        "INFO: compute service is unsupported on %s profile.", label);
    g_autofree char *warning = g_strconcat(message, "\r\n", NULL);

    qtest_irq_intercept_out_named(s, L1, pin);
    qtest_qmp_set_event_callback(s, reject_expansion_lifecycle_event, NULL);
    assert_expansion_idle(s);
    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    g_assert_cmpuint(general(s, 0x10, NULL, 0, 0, reply), ==, 6);
    g_assert_cmpmem(reply, 6, no_processors, 6);
    integer(args, 8);
    g_assert_cmpuint(general(s, 0x1007, args, sizeof(args), 1, reply), ==, 6);
    for (unsigned i = 0; i < G_N_ELEMENTS(codes); i++) {
        uint8_t command[] = {
            3 + i, 0x0f, 0xff, 0xf0, 6, codes[i] >> 8, codes[i], 0,
        };
        uint8_t expected[] = { 0x20 | (3 + i), 0xff, 0xff, 0xff, 0x9b, 0 };
        g_autoptr(QDict) event = NULL;

        send_frame(s, command, sizeof(command), false);
        g_assert_cmpuint(receive(s, reply), ==, sizeof(expected));
        g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
        event = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                         "{'path':%s,'property':'event-subchannel'}}", L1);
        g_assert_cmpuint(qdict_get_int(event, "return"), ==, 8);
        g_assert_cmpuint(general(s, 0x000e, NULL, 0, 0, reply), ==, 11);
        g_assert_cmphex(reply[10], ==, 0);
        assert_expansion_idle(s);
    }
    integer(args, 1);
    g_assert_cmpuint(general(s, 0x1002, args, sizeof(args), 1, reply), ==, 6);
    g_assert_cmpmem(reply, 6, unsupported, 6);
    for (unsigned i = 0; i < G_N_ELEMENTS(commands); i++) {
        size_t n;
        g_autofree char *line = g_strdup_printf("%s\r", commands[i]);
        g_autofree char *expected = g_strconcat(warning, PROMPT, NULL);

        console_send(fd, line);
        console_expect(fd, expected);
        assert_expansion_idle(s);
        text_request(request, &n, 0, commands[i]);
        send_frame(s, request, n, false);
        g_assert_cmpuint(receive(s, reply), >, 7);
        g_assert_cmphex(reply[1], ==, 0xff);
        g_assert_cmphex(reply[4], ==, 0xff);
        g_assert_cmphex(reply[5], ==, 1);
        g_assert_cmphex(reply[6], ==, 1);
        g_assert_cmpstr((char *)reply + 7, ==, message);
        assert_expansion_idle(s);
    }
    /* Ctrl-D cannot enter a processor console. */
    console_send(fd, "\004");
    {
        g_autofree char *expected = g_strconcat(warning, PROMPT, NULL);

        console_expect(fd, expected);
    }
    for (unsigned task = 5; task <= 21; task += 16) {
        size_t n;

        text_request(request, &n, 0, "x");
        set_destination(request, 0x0ffff000 | task);
        send_frame(s, request, n, false);
        g_assert_cmpuint(receive(s, reply), ==, 6);
        g_assert_cmpmem(reply, 6, unsupported, 6);
    }
    {
        const uint8_t output[] = { 0x44, 'x' };

        send_frame(s, output, sizeof(output), false);
        g_assert_cmpuint(general(s, 0x000e, NULL, 0, 0, reply), ==, 11);
        g_assert_cmphex(reply[10], ==, 0);
    }
    assert_expansion_idle(s);
    qtest_qmp_set_event_callback(s, NULL, NULL);
    qtest_system_reset(s);
    assert_expansion_idle(s);
    g_assert_cmpuint(general(s, 3, NULL, 0, 0, reply), ==, 16);
    g_assert_cmphex(reply[15], ==, identity);
    qtest_quit(s);
    close(fd);
}

static void test_expansion_lifecycle_refusal(void)
{
    const char *pins[] = { "node-power", "node-reset", "soft-reset", "nmi" };

    for (unsigned i = 0; i < G_N_ELEMENTS(pins); i++) {
        check_noncompute_lifecycle_refusal(pins[i], "pci-expansion", 0x25);
    }
}

static void test_router_lifecycle_refusal(void)
{
    const char *pins[] = { "node-power", "node-reset", "soft-reset", "nmi" };

    for (unsigned i = 0; i < G_N_ELEMENTS(pins); i++) {
        check_noncompute_lifecycle_refusal(pins[i], "router", 0x52);
    }
}

/* A controller restart must not reset a sibling parser or either UART. */
static void test_router_reboot_isolation(void)
{
    const uint64_t other_base = 0x12000000;
    const uint8_t query[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3, 0 };
    const uint8_t reboot[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x40, 2, 0 };
    const uint8_t success[] = { 0x30, 0, 0, 0, 0, 0 };
    uint8_t reply[131], args[5];
    uint16_t crc = 0xffff;
    int fd;
    QTestState *s = console_start(&fd, ",brick-type=router",
        "-device sgi-l1,id=other,brick-type=ip45,debug-switches=0x123 "
        "-device sgi-l1-uart,id=other-uart,controller=other");
    g_autoptr(QDict) value = NULL;

    qtest_sysbus_mmio_map(s, "/machine/peripheral/other-uart", 0, other_base);
    qtest_irq_intercept_out_named(s, L1, "node-reset");
    qtest_qmp_set_event_callback(s, reject_expansion_lifecycle_event, NULL);
    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    integer(args, 8);
    g_assert_cmpuint(general(s, 0x1007, args, sizeof(args), 1, reply), ==, 6);
    {
        const uint8_t display[] = {
            0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 5, 1, 1, 'k', 'e', 'e', 'p', 0,
        };
        sgi_l1_test_send(s, other_base, display, sizeof(display), false);
        g_assert_cmpuint(sgi_l1_test_receive(s, other_base, reply,
                                           sizeof(reply)), ==, 6);
    }
    /* Stop inside the sibling request and finish it after the local reboot. */
    qtest_writeq(s, other_base, 0x7e);
    for (unsigned i = 0; i < 4; i++) {
        sgi_l1_test_put(s, other_base, query[i]);
    }
    qtest_writeq(s, BASE + 0x18, 0x80);
    qtest_writeq(s, BASE, 13);
    qtest_writeq(s, BASE + 8, 0x42);
    qtest_writeq(s, BASE + 0x18, 3);
    send_frame(s, query, sizeof(query), false);
    send_frame(s, reboot, sizeof(reboot), false);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_cmphex(reply[15], ==, 0x52);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(success));
    g_assert_cmpmem(reply, sizeof(success), success, sizeof(success));
    assert_expansion_idle(s);
    qtest_writeq(s, BASE + 0x18, 0x80);
    g_assert_cmphex(qtest_readq(s, BASE), ==, 13);
    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 0x42);
    qtest_writeq(s, BASE + 0x18, 3);
    value = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                        "{'path':%s,'property':'event-subchannel'}}", L1);
    g_assert_cmpuint(qdict_get_int(value, "return"), ==, 8);
    qobject_unref(value);
    value = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                        "{'path':'/machine/peripheral/other',"
                        "'property':'debug-switches'}}");
    g_assert_cmphex(qdict_get_int(value, "return"), ==, 0x123);
    qobject_unref(value);
    value = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                        "{'path':'/machine/peripheral/other',"
                        "'property':'display-line-2'}}");
    g_assert_cmpstr(qdict_get_str(value, "return"), ==, "keep");
    for (unsigned i = 0; i < sizeof(query); i++) {
        crc = fcs(crc, query[i]);
        if (i >= 4) {
            sgi_l1_test_put(s, other_base, query[i]);
        }
    }
    crc = ~crc;
    sgi_l1_test_put(s, other_base, crc);
    sgi_l1_test_put(s, other_base, crc >> 8);
    qtest_writeq(s, other_base, 0x7e);
    g_assert_cmpuint(sgi_l1_test_receive(s, other_base, reply,
                                       sizeof(reply)), ==, 16);
    g_assert_cmphex(reply[15], ==, 0x34);
    /* The operator reboot clears only this controller's partial UART frame. */
    qtest_writeq(s, BASE, 0x7e);
    for (unsigned i = 0; i < 4; i++) {
        put(s, query[i]);
    }
    console_send(fd, "reboot_l1\r\r");
    console_expect(fd, PROMPT);
    for (unsigned i = 4; i < sizeof(query); i++) {
        put(s, query[i]);
    }
    put(s, crc);
    put(s, crc >> 8);
    qtest_writeq(s, BASE, 0x7e);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    g_assert_cmpuint(general(s, 3, NULL, 0, 0, reply), ==, 16);
    g_assert_cmphex(reply[15], ==, 0x52);
    assert_expansion_idle(s);
    qtest_quit(s);
    close(fd);
}

static void raw_bytes(QTestState *s, const uint8_t *bytes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        qtest_writeq(s, BASE, bytes[i]);
    }
}

/* The link reader's tolerance, from the firmware's frame reader. */
static void test_receive_tolerance(void)
{
    QTestState *s = start();
    const uint8_t identity[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    uint8_t reply[131], big[300];
    uint16_t crc;
    size_t n;

    /*
     * One or two bytes is a short frame; three or four bytes of a request
     * header fail the check. All are dropped and a good frame follows.
     */
    for (unsigned length = 1; length <= 4; length++) {
        uint8_t frame[4] = { 0x10, 0x0f, 0xff, 0xf0 };
        qtest_writeq(s, BASE, 0x7e);
        raw_bytes(s, frame, length);
        qtest_writeq(s, BASE, 0x7e);
        g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
        send_frame(s, identity, sizeof(identity), false);
        expect_identity(s, 16, 0x41);
    }
    /* A well-checked header alone is a request with no destination. */
    crc = ~fcs(0xffff, 0x10);
    qtest_writeq(s, BASE, 0x7e);
    qtest_writeq(s, BASE, 0x10);
    put(s, crc);
    put(s, crc >> 8);
    qtest_writeq(s, BASE, 0x7e);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    /*
     * An escape before the closing flag drops the frame; that flag opens the
     * next one, so the next frame needs no flag of its own.
     */
    qtest_writeq(s, BASE, 0x7e);
    qtest_writeq(s, BASE, 0x10);
    qtest_writeq(s, BASE, 0x7d);
    qtest_writeq(s, BASE, 0x7e);
    crc = 0xffff;
    for (unsigned i = 0; i < sizeof(identity); i++) {
        crc = fcs(crc, identity[i]);
        put(s, identity[i]);
    }
    crc = ~crc;
    put(s, crc);
    put(s, crc >> 8);
    qtest_writeq(s, BASE, 0x7e);
    expect_identity(s, 16, 0x41);
    /* Escape after escape re-arms: the header 0x10 sent as 7d 7d 30. */
    qtest_writeq(s, BASE, 0x7e);
    qtest_writeq(s, BASE, 0x7d);
    qtest_writeq(s, BASE, 0x7d);
    qtest_writeq(s, BASE, 0x30);
    crc = fcs(0xffff, 0x10);
    for (unsigned i = 1; i < sizeof(identity); i++) {
        crc = fcs(crc, identity[i]);
        put(s, identity[i]);
    }
    crc = ~crc;
    put(s, crc);
    put(s, crc >> 8);
    qtest_writeq(s, BASE, 0x7e);
    expect_identity(s, 16, 0x41);
    /* A 136-byte payload is within the 256-byte receive cap. */
    memcpy(big, identity, 4);
    big[4] = 6;
    big[5] = 0;
    big[6] = 0x0e;
    big[7] = 1;
    big[8] = 0xff;
    memset(big + 9, 0x5a, 127);
    n = 136;
    send_frame(s, big, n, false);
    g_assert_cmpuint(receive(s, reply), ==, 11);
    g_assert_cmphex(reply[4], ==, 0);
    /* Two such arguments make 264 bytes: over the cap, dropped, recovered. */
    big[7] = 2;
    big[136] = 0xff;
    memset(big + 137, 0xa5, 127);
    n = 264;
    send_frame(s, big, n, false);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    send_frame(s, identity, sizeof(identity), false);
    expect_identity(s, 16, 0x41);
    qtest_quit(s);
}

/* The PROM-request debugging switch logs each general-task request. */
static void test_request_log(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", RTC);
    const uint8_t identity[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    const uint8_t command[] = { 0x11, 0x0f, 0xff, 0xf0, 3, 0, 0, 1,
                                1, 'l', '1', 0 };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    console_send(fd, "\024l1dbg\r");
    console_expect(fd, ESCAPE "L1 PROM request debugging is off\r\n"
                       RETURN_CPU0);
    console_send(fd, "\024l1dbg promreq on\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    console_send(fd, "\024l1dbg\r");
    console_expect(fd, ESCAPE "L1 PROM request debugging is on\r\n"
                       RETURN_CPU0);
    send_frame(s, identity, sizeof(identity), false);
    expect_identity(s, 16, 0x41);
    /* A command-interpreter request is not logged; it returns its line. */
    send_frame(s, command, sizeof(command), false);
    g_assert_cmpuint(receive(s, reply), ==, 55);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmphex(reply[5], ==, 1);
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "L1REQ: 00041205 - 0003\r\n" RETURN_CPU0);
    console_send(fd, "\024l1dbg promreq on\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    console_send(fd, "\024reboot_l1\r");
    console_expect(fd, ESCAPE);
    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    console_send(fd, "l1dbg\r");
    console_expect(fd, "L1 PROM request debugging is off\r\n" PROMPT);
    console_send(fd, "\004");
    console_expect(fd, ENTER_CPU0);
    send_frame(s, identity, sizeof(identity), false);
    expect_identity(s, 16, 0x41);
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "L1REQ: 00041205 - 0003\r\n"
                       STAMP "L1 booting\r\n" RETURN_CPU0);
    qtest_quit(s);
    close(fd);
}

/* Console output on a subchannel retargets the operator's input to it. */
static void test_console_retarget(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "");
    const uint8_t output[] = { 0x50, 'P', 'R', 'O', 'M' };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    send_frame(s, output, sizeof(output), false);
    console_expect(fd, "PROM");
    console_send(fd, "x");
    console_frame(s, reply, 2);
    g_assert_cmphex(reply[0], ==, 0x10);
    g_assert_cmphex(reply[1], ==, 'x');
    qtest_quit(s);
    close(fd);
}

/*
 * The PROM echoes each keystroke, pads and breaks lines one character per
 * frame: a header, one byte and the check sequence, four bytes between the
 * flags. A header alone with its check is three.
 */
static void test_console_short_frames(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "");
    const uint8_t echo[] = { 0x44, '1' };
    const uint8_t newline[] = { 0x44, '\r' };
    const uint8_t header_only[] = { 0x40 };
    const uint8_t text[] = { 0x40, 'O', 'K' };
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    send_frame(s, echo, sizeof(echo), false);
    console_expect(fd, "1");
    send_frame(s, newline, sizeof(newline), false);
    console_expect(fd, "\r");
    /* Output on subchannel 4 retargets typed input there. */
    console_send(fd, "x");
    console_frame(s, reply, 2);
    g_assert_cmphex(reply[0], ==, 4);
    g_assert_cmphex(reply[1], ==, 'x');
    /* A header alone carries no text; it still retargets input. */
    send_frame(s, header_only, sizeof(header_only), false);
    send_frame(s, text, sizeof(text), false);
    console_expect(fd, "OK");
    console_send(fd, "y");
    console_frame(s, reply, 2);
    g_assert_cmphex(reply[0], ==, 0);
    g_assert_cmphex(reply[1], ==, 'y');
    /* One or two bytes between flags is a short frame, still dropped. */
    qtest_writeq(s, BASE, 0x7e);
    raw_bytes(s, echo, 1);
    qtest_writeq(s, BASE, 0x7e);
    raw_bytes(s, echo, 2);
    qtest_writeq(s, BASE, 0x7e);
    send_frame(s, text, sizeof(text), false);
    console_expect(fd, "OK");
    qtest_quit(s);
    close(fd);
}

static void expect_raw_reply(QTestState *s, const uint8_t *expected,
                             size_t length)
{
    uint8_t actual[131];

    g_assert_cmpuint(length, <=, sizeof(actual));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
    for (size_t i = 0; i < length; i++) {
        actual[i] = qtest_readq(s, BASE);
    }
    g_assert_cmpmem(actual, length, expected, length);
}

static void test_uart_interrupts(void)
{
    QTestState *s = start();
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    uint8_t reply[131];

    send_frame(s, request, sizeof(request), false);
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 1);
    qtest_writeq(s, BASE + 8, 1);
    qtest_writeq(s, BASE + 0x10, 1);
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 4);
    qtest_writeq(s, BASE + 8, 0);
    qtest_irq_intercept_out_named(s, PATH, "uart");
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 8, 3);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 4);
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 4);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 2);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 1);
    qtest_clock_step(s, 1000000000);
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 8, 3);
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE, 0x7e);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 2);
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 0x18, 0x80);
    qtest_writeq(s, BASE, 0x33);
    qtest_writeq(s, BASE + 8, 0xff);
    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 0xff);
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 0x18, 0);
    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 3);
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 1);
    qtest_writeq(s, BASE + 8, 1);
    qtest_writeq(s, BASE + 8, 3);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 0x18, 0x80);
    qtest_writeq(s, BASE, 1);
    qtest_writeq(s, BASE + 8, 0);
    qtest_writeq(s, BASE + 0x18, 0);
    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 3);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 8, 1);
    g_assert_false(qtest_get_irq(s, 0));
    send_frame(s, request, sizeof(request), false);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 8, 0);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
    qtest_writeq(s, BASE + 8, 1);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_false(qtest_get_irq(s, 0));
    qtest_writeq(s, BASE + 8, 0xfc);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 1);
    qtest_writeq(s, BASE + 8, 2);
    g_assert_true(qtest_get_irq(s, 0));
    qtest_system_reset(s);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmphex(qtest_readq(s, BASE + 8), ==, 0);
    g_assert_cmphex(qtest_readq(s, BASE + 0x10), ==, 1);
    qtest_quit(s);
}

static void test_uart_irq_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-irq-migrate-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3 };
    uint8_t reply[131];

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    for (unsigned state = 0; state < 3; state++) {
        QTestState *from = start();
        QTestState *to = qtest_init("-M none -cpu R10000 -S -incoming defer "
                                    "-device sgi-l1,id=l1c" UART);
        qtest_sysbus_mmio_map(to, PATH, 0, BASE);
        qtest_irq_intercept_out_named(to, PATH, "uart");
        qtest_writeq(from, BASE + 8, 3);
        if (state == 0) {
            g_assert_cmphex(qtest_readq(from, BASE + 0x10), ==, 2);
        } else if (state == 2) {
            send_frame(from, request, sizeof(request), false);
        }
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        sgi_wait_migration(from, "completed");
        sgi_wait_migration(to, "completed");
        g_assert_cmpint(qtest_get_irq(to, 0), ==, state != 0);
        if (state == 2) {
            g_assert_cmphex(qtest_readq(to, BASE + 0x10), ==, 4);
            g_assert_cmpuint(receive(to, reply), ==, 16);
        }
        g_assert_cmphex(qtest_readq(to, BASE + 0x10), ==, state ? 2 : 1);
        g_assert_false(qtest_get_irq(to, 0));
        g_assert_cmphex(qtest_readq(to, BASE + 0x10), ==, 1);
        qtest_quit(from);
        qtest_quit(to);
        unlink(socket);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void expect_wire(QTestState *s, const uint8_t *wire, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x61);
        g_assert_cmphex(qtest_readq(s, BASE), ==, wire[i]);
    }
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
}

static uint32_t node_position(QTestState *s, uint32_t address)
{
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 0x0e };
    uint8_t reply[131];
    set_destination(request, address);
    send_frame(s, request, sizeof(request), false);
    g_assert_cmpuint(receive(s, reply), ==, 11);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmphex(reply[5], ==, 1);
    g_assert_cmphex(reply[6], ==, 0);
    return reply[10];
}

static void console_select(QTestState *s, uint32_t argument, int32_t code)
{
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x02, 1,
                          0, argument >> 24, argument >> 16, argument >> 8,
                          argument };
    uint8_t reply[131];
    send_frame(s, request, sizeof(request), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, (uint8_t)code);
    g_assert_cmphex(reply[5], ==, 0);
}

static void test_node_position(void)
{
    QTestState *s = start();
    int fd;
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 0x0e, 0 };
    const uint8_t wire[] = { 0x7e, 0x30, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
                             0x30, 0x98, 0x7e };
    const uint8_t wire_two[] = { 0x7e, 0x30, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2,
                                 0x22, 0xbb, 0x7e };
    const uint8_t two_ints[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 0x0e, 2,
                                 0, 0, 0, 0, 1, 0, 0, 0, 0, 2 };
    const uint8_t text[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 0x0e, 1,
                             1, 'x', 0 };
    const uint8_t select_none[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x02, 0 };
    const uint8_t select_text[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x02, 1,
                                    1, 'x', 0 };
    const uint8_t wire_range[] = { 0x7e, 0x30, 0xff, 0xff, 0xff, 0x97, 0,
                                   0x71, 0x92, 0x7e };
    uint8_t reply[131];

    send_frame(s, request, sizeof(request), false);
    expect_wire(s, wire, sizeof(wire));
    send_frame(s, request, sizeof(request) - 1, false);
    expect_wire(s, wire, sizeof(wire));
    send_frame(s, two_ints, sizeof(two_ints), false);
    expect_wire(s, wire, sizeof(wire));
    send_frame(s, text, sizeof(text), false);
    expect_wire(s, wire, sizeof(wire));
    console_select(s, 4, 0);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 0);
    console_select(s, 0x40, 0);
    send_frame(s, request, sizeof(request), false);
    expect_wire(s, wire_two, sizeof(wire_two));
    console_select(s, 4, 0);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    send_frame(s, select_none, sizeof(select_none), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    send_frame(s, select_text, sizeof(select_text), false);
    expect_wire(s, wire_range, sizeof(wire_range));
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    send_frame(s, request, sizeof(request), false);
    expect_wire(s, wire_two, sizeof(wire_two));
    /* Neither code is served on the command interpreter or the I/O view. */
    set_destination(request, 0x4ffff006);
    send_frame(s, request, sizeof(request), false);
    expect_router_error(s, 16);
    /* The interpreter takes any code but wants one text argument. */
    set_destination(request, 0x0ffff003);
    send_frame(s, request, sizeof(request), false);
    g_assert_cmpuint(receive(s, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    set_destination(request, 0x0ffff006);
    for (unsigned i = 0; i < 2; i++) {
        uint8_t select[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x10, 0x02, 1,
                             0, 0, 0, 0, 0x40 };
        set_destination(select, i ? 0x0ffff003 : 0x4ffff006);
        send_frame(s, select, sizeof(select), false);
        if (i) {
            g_assert_cmpuint(receive(s, reply), ==, 6);
            g_assert_cmphex(reply[4], ==, 0x9c);
        } else {
            expect_router_error(s, 16);
        }
    }
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    /*
     * A node reset does not reach the controller; a controller restart does.
     */
    qtest_system_reset(s);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    qtest_quit(s);

    s = qtest_init("-M none -cpu R10000 -S "
                   "-device sgi-l1,id=l1c,node-position=2" UART);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    console_select(s, 4, 0);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    /* Position bits are only ever or-ed in: from 2, bit 5 makes 3. */
    console_select(s, 0x20, 0);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 3);
    qtest_system_reset(s);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 3);
    qtest_quit(s);

    s = console_start(&fd, ",node-position=2", "");
    console_expect(fd, POWERING "entering console mode  " ID " CPU0, "
                       "<CTRL_T> to escape to L1\r\n");
    console_select(s, 0x20, 0);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 3);
    console_send(fd, "\024reboot_l1\r");
    console_expect(fd, ESCAPE);
    /* The prompt proves the restart ran before the next frame is sent. */
    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    g_assert_cmpuint(node_position(s, 0x0ffff006), ==, 2);
    qtest_quit(s);
    close(fd);
}

static void test_node_position_range(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*node-position must be 0 to 3*");
        return;
    }
    s = qtest_init("-M none -cpu R10000 -S "
                   "-device sgi-l1,id=l1c,node-position=4" UART);
    qtest_quit(s);
}

static void test_node_position_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-position-migrate-XXXXXX",
                                         &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from = start(), *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    to = qtest_init("-M none -cpu R10000 -S -incoming defer "
                    "-device sgi-l1,id=l1c" UART);
    qtest_sysbus_mmio_map(to, PATH, 0, BASE);
    console_select(from, 0x60, 0);
    g_assert_cmpuint(node_position(from, 0x0ffff006), ==, 3);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    g_assert_cmpuint(node_position(to, 0x0ffff006), ==, 3);
    qtest_quit(from);
    qtest_quit(to);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_uart_unlinked(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*L1 UART window needs a controller link*");
        return;
    }
    s = qtest_init("-M none -cpu R10000 -S -device sgi-l1-uart,id=l1");
    qtest_quit(s);
}

static void test_uart_shared(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*L1 controller already has a UART window*");
        return;
    }
    s = qtest_init("-M none -cpu R10000 -S -device sgi-l1,id=l1c" UART
                   " -device sgi-l1-uart,id=l2,controller=l1c");
    qtest_quit(s);
}

static size_t general(QTestState *s, uint16_t code, const uint8_t *args,
                      size_t args_len, unsigned count, uint8_t *reply)
{
    uint8_t request[136] = { 0x10, 0x0f, 0xff, 0xf0, 6, code >> 8, code,
                             count };
    size_t n = 8;

    if (args_len) {
        memcpy(request + 8, args, args_len);
        n += args_len;
    }
    send_frame(s, request, n, false);
    return receive(s, reply);
}

static void integer(uint8_t *out, uint32_t value)
{
    out[0] = 0;
    out[1] = value >> 24;
    out[2] = value >> 16;
    out[3] = value >> 8;
    out[4] = value;
}

static void assert_l1_revision(QTestState *s, uint32_t major,
                               uint32_t minor, uint32_t patch)
{
    uint8_t expected[21] = { 0x30, 0, 0, 0, 0, 3 };
    uint8_t reply[131];

    integer(expected + 6, major);
    integer(expected + 11, minor);
    integer(expected + 16, patch);
    g_assert_cmpuint(general(s, 0x0005, NULL, 0, 0, reply), ==,
                     sizeof(expected));
    g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
}

/*
 * The read-only rows the firmware serves that the model answers from state.
 */
static void test_general_reads(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S -device sgi-l1,id=l1c,"
                               "revision-major=1,revision-minor=44,"
                               "revision-patch=0,debug-switches=0x10d,"
                               "system-serial=L1234567,partition=3" UART);
    uint8_t reply[131], args[10];
    static const uint8_t revision[] = { 0x30, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1,
                                        0, 0, 0, 0, 44, 0, 0, 0, 0, 0 };
    static const uint8_t serial[] = { 0x30, 0, 0, 0, 0, 1, 1,
                                      'L', '1', '2', '3', '4', '5', '6', '7',
                                      0 };

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    /* 0x0001 debug switches, 0x0009 partition: stored settings. */
    g_assert_cmpuint(general(s, 0x0001, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[9], ==, 0x01);
    g_assert_cmphex(reply[10], ==, 0x0d);
    g_assert_cmpuint(general(s, 0x0009, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 3);
    /* 0x1001 writes the switches; 0x1006 the partition; both answer 0. */
    integer(args, 0x4);
    g_assert_cmpuint(general(s, 0x1001, args, 5, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmpuint(general(s, 0x0001, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 4);
    integer(args, 7);
    g_assert_cmpuint(general(s, 0x1006, args, 5, 1, reply), ==, 6);
    g_assert_cmpuint(general(s, 0x0009, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 7);
    g_assert_cmpuint(general(s, 0x1001, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    /* 0x0005 firmware revision, 0x0008 system serial. */
    g_assert_cmpuint(general(s, 0x0005, NULL, 0, 0, reply), ==,
                     sizeof(revision));
    g_assert_cmpmem(reply, sizeof(revision), revision, sizeof(revision));
    g_assert_cmpuint(general(s, 0x0008, NULL, 0, 0, reply), ==,
                     sizeof(serial));
    g_assert_cmpmem(reply, sizeof(serial), serial, sizeof(serial));
    /* 0x0004 brick serial: none configured, minus 104. */
    g_assert_cmpuint(general(s, 0x0004, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    /* 0x000a port speeds, 0x000b the two-bit setting, 0x1008 sets it. */
    g_assert_cmpuint(general(s, 0x000a, NULL, 0, 0, reply), ==, 16);
    g_assert_cmpuint(general(s, 0x000b, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 0);
    integer(args, 2);
    g_assert_cmpuint(general(s, 0x1008, args, 5, 1, reply), ==, 6);
    g_assert_cmpuint(general(s, 0x000b, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 2);
    integer(args, 7);
    g_assert_cmpuint(general(s, 0x1008, args, 5, 1, reply), ==, 6);
    g_assert_cmpuint(general(s, 0x000b, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[10], ==, 3);
    /* 0x000c, 0x000d: no attached bricks, so rack 0 bay 0 type 0 per port. */
    g_assert_cmpuint(general(s, 0x000c, NULL, 0, 0, reply), ==, 6 + 8 * 5);
    g_assert_cmphex(reply[5], ==, 8);
    g_assert_cmpuint(general(s, 0x000d, NULL, 0, 0, reply), ==, 6 + 4 * 5);
    /* 0x000f last event reasons: none yet, then COMMAND after a reset. */
    g_assert_cmpuint(general(s, 0x000f, NULL, 0, 0, reply), ==, 16);
    /* 0x0010 processor masks: two processors known. */
    g_assert_cmpuint(general(s, 0x0010, NULL, 0, 0, reply), ==, 6 + 4 * 5);
    g_assert_cmphex(reply[10], ==, 1);
    g_assert_cmphex(reply[15], ==, 2);
    /* 0x0011 scan record: not modeled, minus 106 with a status. */
    g_assert_cmpuint(general(s, 0x0011, NULL, 0, 0, reply), ==, 11);
    g_assert_cmphex(reply[4], ==, 0x96);
    /* 0x4000 inventory: empty, minus 104. */
    g_assert_cmpuint(general(s, 0x4000, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    /* 0x0007 EEPROM format: nothing configured, minus 104 for any index. */
    integer(args, 0);
    g_assert_cmpuint(general(s, 0x0007, args, 5, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    integer(args, 9);
    g_assert_cmpuint(general(s, 0x0007, args, 5, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    /* Codes with no handler in this image answer minus 101. */
    g_assert_cmpuint(general(s, 0x2000, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9b);
    g_assert_cmpuint(general(s, 0x4001, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9b);
    qtest_quit(s);
}

static void test_missing_revision(void)
{
    QTestState *s = start();
    uint8_t reply[131];
    const uint8_t unavailable[] = { 0x30, 0xff, 0xff, 0xff, 0x98, 0 };

    g_assert_cmpuint(general(s, 0x0005, NULL, 0, 0, reply), ==,
                     sizeof(unavailable));
    g_assert_cmpmem(reply, sizeof(unavailable), unavailable,
                    sizeof(unavailable));
    qtest_quit(s);
}

static void test_port_speed(void)
{
    QTestState *s;
    uint8_t reply[131];
    const uint8_t default_reply[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    const uint8_t ip53[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0
    };

    s = start();
    g_assert_cmpuint(general(s, 0x000a, NULL, 0, 0, reply), ==,
                     sizeof(default_reply));
    g_assert_cmpmem(reply, sizeof(default_reply), default_reply,
                    sizeof(default_reply));
    qtest_quit(s);

    s = qtest_init(
        "-M none -cpu R10000 -S -device "
        "sgi-l1,id=l1c,port-speed-first=1" UART);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    g_assert_cmpuint(general(s, 0x000a, NULL, 0, 0, reply), ==,
                     sizeof(ip53));
    g_assert_cmpmem(reply, sizeof(ip53), ip53, sizeof(ip53));
    qtest_system_reset(s);
    g_assert_cmpuint(general(s, 0x000a, NULL, 0, 0, reply), ==,
                     sizeof(ip53));
    g_assert_cmpmem(reply, sizeof(ip53), ip53, sizeof(ip53));
    qtest_quit(s);
}

static uint64_t l1_port_speed_first(QTestState *s)
{
    g_autoptr(QDict) result = qtest_qmp(s,
        "{'execute':'qom-get','arguments':"
        "{'path':'/machine/node0/l1','property':'port-speed-first'}}");

    return qdict_get_uint(result, "return");
}

static void assert_machine_port_speed(QTestState *s, uint32_t first)
{
    const uint8_t zero_reply[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    const uint8_t one_reply[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0
    };
    const uint8_t *expected = first ? one_reply : zero_reply;
    uint8_t reply[131];

    g_assert_cmpuint(l1_port_speed_first(s), ==, first);
    qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
    g_assert_cmpuint(general(s, 0x000a, NULL, 0, 0, reply), ==,
                     sizeof(zero_reply));
    g_assert_cmpmem(reply, sizeof(zero_reply), expected, sizeof(zero_reply));
}

static void assert_machine_irouter_brick(QTestState *s, bool selected,
                                         uint32_t type_code)
{
    static const char *const type_names[256] = {
        [0x37] = "Chimera Server",
        [0x39] = "Chimera WS",
        [0x51] = "Rackmount WS",
    };
    uint8_t request[53];
    g_autoptr(QDict) result = qtest_qmp(s,
        "{'execute':'qom-get','arguments':"
        "{'path':'/machine/node0/l1','property':'irouter-compat'}}");

    g_assert_cmpint(qdict_get_bool(result, "return"), ==, selected);
    qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
    g_assert_cmpuint(irouter_brick_request(request), ==, sizeof(request));
    if (selected && !type_names[type_code]) {
        /*
         * No captured reply names this type, so the model answers
         * nothing rather than invent a label.
         */
        send_frame_at(s, BASE, request, sizeof(request));
        g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    } else if (selected) {
        g_autofree char *text = g_strdup_printf(
            "rack: 001, slot: 01, partition: none, type: %s [?MB flash], "
            "serial:(null), source: OTHER\n\n", type_names[type_code]);

        send_frame_at(s, BASE, request, sizeof(request));
        irouter_expect_exact_brick_reply(s, BASE, 0x00041215, 0x00041003,
                                         text);
    } else {
        send_frame_at(s, BASE, request, sizeof(request));
        expect_router_error(s, 16);
    }
}

static void cpu_context_field(const uint8_t *area, size_t extent,
                              size_t *offset, uint8_t *descriptor,
                              const uint8_t **payload, size_t *length)
{
    g_assert_cmpuint(*offset, <, extent - 1);
    *descriptor = area[*offset];
    *length = *descriptor & 0x3f;
    (*offset)++;
    g_assert_cmpuint(*offset + *length, <=, extent - 1);
    *payload = area + *offset;
    *offset += *length;
}

static void assert_cpu_context_record(QTestState *s, uint32_t word,
                                      uint32_t cpu_mhz, uint32_t hub_mhz,
                                      const char *name, const char *part,
                                      const char *revision,
                                      uint8_t *reply, size_t reply_size)
{
    const char *prefix[] = { "SYNTHETIC", name ? name : "", "EMUN00",
                             part ? part : "" };
    const uint8_t *payload;
    size_t length, offset = 6, extent;
    uint8_t descriptor;
    uint8_t sum = 0;
    uint8_t expected[4];
    size_t reply_length;
    const uint8_t *area;
    static const uint8_t field_descriptors[] = {
        0x00, 0x04, 0x00, 0x00, 0x00,
        0x04, 0x04, 0x00, 0x00, 0x00,
    };

    reply_length = eeprom_read(s, 0, 2, 0, 2, reply);
    g_assert_cmpuint(reply_length, ==, 14);
    g_assert_cmphex(reply[12], ==, 0x02);
    extent = reply[13] * 8;
    g_assert_cmpuint(extent, >, 0);
    g_assert_cmpuint(extent + 12, <=, reply_size);
    reply_length = eeprom_read(s, 0, 2, 0, extent, reply);
    g_assert_cmpuint(reply_length, ==, 12 + extent);
    area = reply + 12;

    g_assert_cmphex(area[0], ==, 0x02);
    for (size_t i = 2; i < 6; i++) {
        g_assert_cmphex(area[i], ==, 0);
    }
    for (size_t i = 0; i < extent; i++) {
        sum += area[i];
    }
    g_assert_cmphex(sum, ==, 0);

    for (unsigned int i = 0; i < 4; i++) {
        cpu_context_field(area, extent, &offset, &descriptor, &payload,
                          &length);
        g_assert_cmphex(descriptor, ==, 0xc0 | strlen(prefix[i]));
        g_assert_cmpuint(length, ==, strlen(prefix[i]));
        g_assert_cmpmem(payload, length, prefix[i], length);
    }
    g_assert_cmpuint(offset, <, extent);
    g_assert_cmphex(area[offset++], ==, 0);
    cpu_context_field(area, extent, &offset, &descriptor, &payload, &length);
    g_assert_cmphex(descriptor, ==,
                    0xc0 | strlen(revision ? revision : ""));
    g_assert_cmpuint(length, ==, strlen(revision ? revision : ""));
    g_assert_cmpmem(payload, length, revision ? revision : "", length);
    cpu_context_field(area, extent, &offset, &descriptor, &payload, &length);
    g_assert_cmphex(descriptor, ==, 0x01);
    g_assert_cmphex(payload[0], ==, 0);
    cpu_context_field(area, extent, &offset, &descriptor, &payload, &length);
    g_assert_cmphex(descriptor, ==, 0xc2);
    g_assert_cmpmem(payload, length, "00", 2);

    cpu_context_field(area, extent, &offset, &descriptor, &payload, &length);
    g_assert_cmphex(descriptor, ==, 0x01);
    g_assert_cmphex(payload[0], ==, 0x03);
    for (unsigned int i = 0; i < ARRAY_SIZE(field_descriptors); i++) {
        cpu_context_field(area, extent, &offset, &descriptor, &payload,
                          &length);
        g_assert_cmphex(descriptor, ==, field_descriptors[i]);
        if (i == 1 || i == 5 || i == 6) {
            uint32_t value = i == 1 ? word : i == 5 ? hub_mhz : cpu_mhz;

            g_assert_cmpuint(length, ==, 4);
            stl_be_p(expected, value);
            g_assert_cmpmem(payload, length, expected, sizeof(expected));
        } else {
            g_assert_cmpuint(length, ==, 0);
        }
    }
    for (unsigned int i = 0; i < 3; i++) {
        cpu_context_field(area, extent, &offset, &descriptor, &payload,
                          &length);
        g_assert_cmphex(descriptor, ==, 0x04);
        g_assert_cmpuint(length, ==, 4);
        g_assert_cmphex(ldl_be_p(payload), ==, 0);
    }
    g_assert_cmphex(area[offset++], ==, 0xc1);
    g_assert_cmpuint(extent, ==, (offset + 1 + 7) / 8 * 8);
    while (offset < extent - 1) {
        g_assert_cmphex(area[offset++], ==, 0);
    }
}

/* Request 0x0003: the host's type locally, the G2's 'V' for 0x4ffff006. */
static void test_onyx4_g2_type_request(void)
{
    g_autofree char *flash = NULL, *data = NULL, *clock = NULL;
    static const struct {
        const char *topology;
        bool g2;
    } runs[] = { { "onyx4-g2", true }, { "onyx4", false } };
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3, 0 };
    uint8_t reply[160];
    int fd;

    fd = g_file_open_tmp("sn1-l1-g2-flash-XXXXXX", &flash, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, 16 * MiB), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-g2-data-XXXXXX", &data, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, 0x8000), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-g2-clock-XXXXXX", &clock, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);

    for (unsigned int i = 0; i < G_N_ELEMENTS(runs); i++) {
        QTestState *s = qtest_initf(
            "-M onyx4,topology=%s,nvram0=sgi-ds1742-data-io9,"
            "nvram0-clock=sgi-ds1742-clock-io9 -m 8G -smp 4 "
            "-cpu R16000,reset-mode=0x00edb385 "
            "-drive if=pflash,index=0,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw "
            "-display none -S", runs[i].topology, flash, data, clock);

        qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
        set_destination(request, 0x0ffff006);
        send_frame(s, request, sizeof(request), false);
        g_assert_cmpuint(receive(s, reply), ==, 16);
        g_assert_cmphex(reply[15], ==, '7');
        g_assert_cmphex(ldl_be_p(reply + 7), ==, (1 << 6) | 1);
        set_destination(request, 0x4ffff006);
        send_frame(s, request, sizeof(request), false);
        if (runs[i].g2) {
            g_assert_cmpuint(receive(s, reply), ==, 16);
            g_assert_cmphex(reply[15], ==, 'V');
            g_assert_cmphex(ldl_be_p(reply + 7), ==, (1 << 6) | 2);
        } else {
            expect_router_error(s, 16);
        }
        qtest_quit(s);
    }
}

static void test_machine_node_board_profiles(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *flash = NULL, *data = NULL, *clock = NULL;
    g_autofree char *override_path = NULL;
    QTestState *s;
    static const struct {
        const char *machine;
        const char *memory;
        unsigned int cpus;
        const char *reset_mode;
        const char *scache_bytes;
        const char *name;
        const char *part;
        const char *revision;
        uint8_t brick_type;
        int l1_revision[3];
        uint32_t firmware_word;
        uint32_t cpu_mhz;
        uint32_t hub_mhz;
        bool ds1742;
    } profiles[] = {
        { "origin350", "2G", 4, "0x009bad85", "0x400000",
          "IP53_4CPU", "030-1868-001", "-C", 0x37, { 1, 18, 5 },
          0x589bad85, 700, 200 },
        { "onyx350,topology=onyx350-ip53", "8G", 4,
          "0x009caf85", "0x800000", "IP53_4CPU", "030-2013-001", "-D",
          0x38, { 1, 18, 5 }, 0x549caf85, 800, 200 },
        { "tezro,topology=tezro-one-processor", "4G", 1,
          "0x009bad85", "0x400000", NULL, NULL, NULL, 0x39,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        { "tezro,topology=tezro-one-processor,l1-type-code=55", "4G", 1,
          "0x009bad85", "0x400000", NULL, NULL, NULL, 0x37,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        /*
         * The IP53 Tezro boards the published inventories show
         * (see docs/system/mips/sgi/ip53.rst, "Identity"); no
         * one-processor board has been captured, so one processor keeps
         * the generic record. The rack's first enclosure takes the
         * tower's record for its processor count.
         */
        { "tezro,topology=tezro-ip53", "4G", 4,
          "0x009bad85", "0x400000", "IP53_4CPU", "030-1868-001", "-C", 0x39,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        { "tezro,topology=tezro-ip53", "4G", 2,
          "0x009bad85", "0x400000", "IP53_2CPU", "030-1869-001", "-C", 0x39,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        { "tezro,topology=tezro-rack-ip53", "4G", 1,
          "0x009bad85", "0x400000", NULL, NULL, NULL, 0x51,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        { "tezro,topology=tezro-rack-ip53", "4G", 4,
          "0x009bad85", "0x400000", "IP53_4CPU", "030-1868-001", "-C", 0x51,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        { "tezro,topology=tezro-rack-ip53", "4G", 2,
          "0x009bad85", "0x400000", "IP53_2CPU", "030-1869-001", "-C", 0x51,
          { 1, 48, 1 }, 0x589bad85, 700, 200 },
        /*
         * The 800 MHz revision 2.2 boards (the Origin 350 and the Tezro
         * offer them with processor=): their own part, flash word and
         * clock in the node-board and CPU context records.
         */
        { "origin350,topology=origin350-ip53,processor=r16000-800mhz-8mb-rev22",
          "2G", 4, "0x009caf85", "0x800000", "IP53_4CPU", "030-1959-003",
          "-C", 0x37, { 1, 18, 5 }, 0x549caf85, 800, 200 },
        { "tezro,topology=tezro-ip53,processor=r16000-800mhz-4mb-rev22", "4G", 4,
          "0x009baf85", "0x400000", "IP53_4CPU", "030-1956-002", "-C", 0x39,
          { 1, 48, 1 }, 0x549baf85, 800, 200 },
        { "tezro,topology=tezro-ip53,processor=r16000-800mhz-8mb-rev22", "4G", 4,
          "0x009caf85", "0x800000", "IP53_4CPU", "030-1959-003", "-C", 0x39,
          { 1, 48, 1 }, 0x549caf85, 800, 200 },
        { "tezro,topology=tezro-rack-ip53,processor=r16000-800mhz-4mb-rev22",
          "4G", 4, "0x009baf85", "0x400000", "IP53_4CPU", "030-1956-002",
          "-C", 0x51, { 1, 48, 1 }, 0x549baf85, 800, 200 },
        { "tezro,topology=tezro-rack-ip53,processor=r16000-800mhz-8mb-rev22",
          "4G", 4, "0x009caf85", "0x800000", "IP53_4CPU", "030-1959-003",
          "-C", 0x51, { 1, 48, 1 }, 0x549caf85, 800, 200 },
        /*
         * The IP59 node boards: the captured four-processor record, and
         * the two-processor one where the topology fits two.
         */
        { "origin350,topology=origin350-ip59", "2G", 4,
          "0x00edb385", "0x1000000", "IP59_4CPU", "030-1989-003", "-C", 0x37,
          { 1, 18, 5 }, 0x4aedb385, 1000, 200 },
        { "onyx350,topology=onyx350-ip59", "8G", 4,
          "0x00edb385", "0x1000000", "IP59_4CPU", "030-1989-003", "-C", 0x38,
          { 1, 18, 5 }, 0x4aedb385, 1000, 200 },
        { "onyx4,topology=onyx4", "8G", 4,
          "0x00edb385", "0x1000000", "IP59_4CPU", "030-1989-003", "-C", 0x37,
          { 1, 18, 5 }, 0x4aedb385, 1000, 200 },
        { "tezro,topology=tezro-ip59", "4G", 4,
          "0x00edb385", "0x1000000", "IP59_4CPU", "030-1989-003", "-C", 0x39,
          { 1, 48, 1 }, 0x4aedb385, 1000, 200 },
        { "tezro,topology=tezro-ip59", "4G", 2,
          "0x00edb385", "0x1000000", "IP59_2CPU", "030-2059-002", "A", 0x39,
          { 1, 48, 1 }, 0x4aedb385, 1000, 200 },
        { "tezro,topology=tezro-rack-ip59", "4G", 4,
          "0x00edb385", "0x1000000", "IP59_4CPU", "030-1989-003", "-C", 0x51,
          { 1, 48, 1 }, 0x4aedb385, 1000, 200 },
        /* The rack Tezro is where the two-processor board was captured. */
        { "tezro,topology=tezro-rack-ip59", "4G", 2,
          "0x00edb385", "0x1000000", "IP59_2CPU", "030-2059-002", "A", 0x51,
          { 1, 48, 1 }, 0x4aedb385, 1000, 200 },
    };
    int fd;

    fd = g_file_open_tmp("sn1-l1-node-board-flash-XXXXXX", &flash, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16 * MiB), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-node-board-data-XXXXXX", &data, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 0x8000), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-node-board-clock-XXXXXX", &clock, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-node-board-override-XXXXXX",
                         &override_path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);

    for (unsigned int i = 0; i < G_N_ELEMENTS(profiles); i++) {
        uint8_t reply[160];
        const char *storage_options = profiles[i].ds1742 ? "" :
            ",nvram0=sgi-ds1742-data-io9,"
            "nvram0-clock=sgi-ds1742-clock-io9";
        fd = open(data, O_WRONLY | O_TRUNC);
        g_assert_cmpint(fd, >=, 0);
        g_assert_cmpint(ftruncate(fd, profiles[i].ds1742 ? 0x800 :
                                  0x8000), ==, 0);
        g_assert_cmpint(close(fd), ==, 0);

        s = qtest_initf("-M %s%s -m %s -smp %u "
                        "-cpu R16000,"
                        "reset-mode=%s "
                        "-drive if=pflash,index=0,file=%s,format=raw "
                        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                        "format=raw "
                        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                        "format=raw -display none -S",
                        profiles[i].machine, storage_options,
                        profiles[i].memory,
                        profiles[i].cpus, profiles[i].reset_mode, flash, data,
                        clock);
        qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
        {
            assert_l1_revision(s, profiles[i].l1_revision[0],
                               profiles[i].l1_revision[1],
                               profiles[i].l1_revision[2]);
        }
        g_assert_cmpuint(general(s, 0x0003, NULL, 0, 0, reply), ==, 16);
        g_assert_cmphex(reply[15], ==, profiles[i].brick_type);
        if (profiles[i].firmware_word) {
            g_assert_cmpuint(eeprom_read(s, 0, 1, 0,
                                         sizeof(expected_chassis), reply), ==,
                             12 + sizeof(expected_chassis));
            g_assert_cmpmem(reply + 12, sizeof(expected_chassis),
                            expected_chassis, sizeof(expected_chassis));
            assert_cpu_context_record(s, profiles[i].firmware_word,
                                      profiles[i].cpu_mhz,
                                      profiles[i].hub_mhz, profiles[i].name,
                                      profiles[i].part, profiles[i].revision,
                                      reply, sizeof(reply));
            qtest_system_reset(s);
            g_assert_cmpuint(eeprom_read(s, 0, 1, 0,
                                         sizeof(expected_chassis), reply), ==,
                             12 + sizeof(expected_chassis));
            assert_cpu_context_record(s, profiles[i].firmware_word,
                                      profiles[i].cpu_mhz,
                                      profiles[i].hub_mhz, profiles[i].name,
                                      profiles[i].part, profiles[i].revision,
                                      reply, sizeof(reply));
        } else {
            g_assert_cmpuint(eeprom_read(s, 0, 2, 0, 1, reply), ==, 6);
            g_assert_cmphex(reply[4], ==, 0x98);
            qtest_system_reset(s);
        }
        {
            assert_l1_revision(s, profiles[i].l1_revision[0],
                               profiles[i].l1_revision[1],
                               profiles[i].l1_revision[2]);
        }
        g_assert_cmpuint(general(s, 0x0003, NULL, 0, 0, reply), ==, 16);
        g_assert_cmphex(reply[15], ==, profiles[i].brick_type);
        qtest_quit(s);
    }

    {
        const char *machine =
            "tezro,topology=tezro-one-processor,l1-revision=2.3.4";
        uint8_t reply[160];

        s = qtest_initf("-M %s,"
                            "nvram0=sgi-ds1742-data-io9,"
                            "nvram0-clock=sgi-ds1742-clock-io9 -m 4G -smp 1 "
                        "-cpu R16000,"
                        "reset-mode=0x009bad85"
                        " "
                        "-drive if=pflash,index=0,file=%s,format=raw "
                        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                        "format=raw "
                        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                        "format=raw -display none -S", machine, flash, data,
                        clock);
        qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
        assert_l1_revision(s, 2, 3, 4);
        assert_cpu_context_record(s, 0x589bad85, 700, 200, NULL, NULL, NULL,
                                  reply, sizeof(reply));
        qtest_system_reset(s);
        assert_l1_revision(s, 2, 3, 4);
        assert_cpu_context_record(s, 0x589bad85, 700, 200, NULL, NULL, NULL,
                                  reply, sizeof(reply));
        qtest_quit(s);
    }

    for (unsigned int i = 0; i < G_N_ELEMENTS(profiles); i++) {
        if (!profiles[i].firmware_word) {
            continue;
        }
        for (unsigned int override = 0; override < 2; override++) {
            const uint8_t raw[] = { 0x46, 0xba };
            const char *property = override == 0 ? "chassis-eeprom.0" :
                                                   "board-eeprom.0";
            g_autofree char *machine = NULL;
            uint8_t reply[160];

            g_assert_true(g_file_set_contents(override_path, (const char *)raw,
                                              sizeof(raw), &error));
            g_assert_no_error(error);
            machine = g_strdup_printf("%s,%s=%s", profiles[i].machine,
                                      property, override_path);
            s = qtest_initf("-M %s,"
                            "nvram0=sgi-ds1742-data-io9,"
                            "nvram0-clock=sgi-ds1742-clock-io9 -m %s -smp %u "
                            "-cpu R16000,"
                            "reset-mode=%s "
                            "-drive if=pflash,index=0,file=%s,format=raw "
                            "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                            "format=raw "
                            "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                            "format=raw -display none -S",
                            machine, profiles[i].memory, profiles[i].cpus,
                            profiles[i].reset_mode,
                            flash, data, clock);
            qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
            if (override == 0) {
                g_assert_cmpuint(eeprom_read(s, 0, 1, 0, sizeof(raw), reply),
                                 ==, 12 + sizeof(raw));
                g_assert_cmpmem(reply + 12, sizeof(raw), raw, sizeof(raw));
                assert_cpu_context_record(s, profiles[i].firmware_word,
                                          profiles[i].cpu_mhz,
                                          profiles[i].hub_mhz,
                                          profiles[i].name, profiles[i].part,
                                          profiles[i].revision, reply,
                                          sizeof(reply));
            } else {
                g_assert_cmpuint(eeprom_read(s, 0, 1, 0,
                                             sizeof(expected_chassis), reply),
                                 ==, 12 + sizeof(expected_chassis));
                g_assert_cmpmem(reply + 12, sizeof(expected_chassis),
                                expected_chassis, sizeof(expected_chassis));
                g_assert_cmpuint(eeprom_read(s, 0, 2, 0, sizeof(raw), reply),
                                 ==, 12 + sizeof(raw));
                g_assert_cmpmem(reply + 12, sizeof(raw), raw, sizeof(raw));
            }
            qtest_quit(s);
        }
    }

    {
        const uint8_t raw[] = { 0x46, 0xba };
        g_autofree char *machine = NULL;
        uint8_t reply[160];

        g_assert_true(g_file_set_contents(override_path, (const char *)raw,
                                          sizeof(raw), &error));
        g_assert_no_error(error);
        machine = g_strdup_printf(
            "%s,chassis-eeprom.0=%s,board-eeprom.0=%s",
            profiles[0].machine, override_path, override_path);
        s = qtest_initf("-M %s,"
                            "nvram0=sgi-ds1742-data-io9,"
                            "nvram0-clock=sgi-ds1742-clock-io9 -m %s -smp %u "
                        "-cpu R16000,"
                        "reset-mode=%s "
                        "-drive if=pflash,index=0,file=%s,format=raw "
                        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                        "format=raw "
                        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                        "format=raw -display none -S",
                        machine, profiles[0].memory, profiles[0].cpus,
                        profiles[0].reset_mode,
                        flash, data, clock);
        qtest_sysbus_mmio_map(s, "/machine/node0/l1-uart", 0, BASE);
        g_assert_cmpuint(eeprom_read(s, 0, 1, 0, sizeof(raw), reply), ==,
                         12 + sizeof(raw));
        g_assert_cmpmem(reply + 12, sizeof(raw), raw, sizeof(raw));
        g_assert_cmpuint(eeprom_read(s, 0, 2, 0, sizeof(raw), reply), ==,
                         12 + sizeof(raw));
        g_assert_cmpmem(reply + 12, sizeof(raw), raw, sizeof(raw));
        qtest_system_reset(s);
        g_assert_cmpuint(eeprom_read(s, 0, 1, 0, sizeof(raw), reply), ==,
                         12 + sizeof(raw));
        g_assert_cmpmem(reply + 12, sizeof(raw), raw, sizeof(raw));
        g_assert_cmpuint(eeprom_read(s, 0, 2, 0, sizeof(raw), reply), ==,
                         12 + sizeof(raw));
        g_assert_cmpmem(reply + 12, sizeof(raw), raw, sizeof(raw));
        qtest_quit(s);
    }

    g_unlink(flash);
    g_unlink(data);
    g_unlink(clock);
    g_unlink(override_path);
}

static void test_machine_cpu_context_global_overrides(void)
{
    GError *error = NULL;
    g_autofree char *flash = NULL, *data = NULL, *clock = NULL;
    int fd;
    static const struct {
        const char *machine;
        const char *memory;
        const char *cpus;
        const char *cpu;
    } profiles[] = {
        { "origin350,nvram0=sgi-ds1742-data-io9,"
          "nvram0-clock=sgi-ds1742-clock-io9", "2G", "4",
          "R16000,reset-mode=0x009bad85" },
        { "onyx350,topology=onyx350-ip53,"
          "nvram0=sgi-ds1742-data-io9,"
          "nvram0-clock=sgi-ds1742-clock-io9", "8G",
          "4", "R16000,reset-mode=0x009caf85" },
        { "tezro,topology=tezro-one-processor,"
          "nvram0=sgi-ds1742-data-io9,"
          "nvram0-clock=sgi-ds1742-clock-io9", "4G", "1",
          "R16000,reset-mode=0x009bad85" },
        { "onyx4,topology=onyx4,"
          "nvram0=sgi-ds1742-data-io9,"
          "nvram0-clock=sgi-ds1742-clock-io9",
          "8G", "4", "R16000,"
          "reset-mode=0x00edb385" },
        { "origin300", "512M", "2", "R14000" },
    };
    static const struct {
        const char *name;
        const char *value;
    } properties[] = {
        { "cpu-context-present", "true" },
        { "cpu-mode-word", "0x569cad85" },
        { "cpu-clock-hz", "700000000" },
        { "hub-clock-hz", "200000000" },
    };

    fd = g_file_open_tmp("sn1-l1-context-global-flash-XXXXXX", &flash,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16 * MiB), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-context-global-data-XXXXXX", &data,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 0x8000), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-context-global-clock-XXXXXX", &clock,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);

    for (unsigned int i = 0; i < ARRAY_SIZE(profiles); i++) {
        for (unsigned int j = 0; j < ARRAY_SIZE(properties); j++) {
            g_autofree char *global = g_strdup_printf(
                "sgi-l1.%s=%s", properties[j].name, properties[j].value);
            g_autofree char *flash_drive = g_strdup_printf(
                "if=pflash,index=0,file=%s,format=raw", flash);
            g_autofree char *data_drive = g_strdup_printf(
                "if=none,id=sgi-ds1742-data-io9,file=%s,format=raw", data);
            g_autofree char *clock_drive = g_strdup_printf(
                "if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw", clock);
            const char *args[] = {
                qtest_qemu_binary(NULL), "-M", profiles[i].machine,
                "-m", profiles[i].memory, "-smp", profiles[i].cpus,
                "-cpu", profiles[i].cpu, "-global", global,
                "-drive", flash_drive, "-drive", data_drive,
                "-drive", clock_drive,
                "-display", "none", "-S", "-qmp", "stdio", NULL,
            };

            assert_launch_rejected(args,
                                   "machine-owned L1 CPU context property");
        }
    }
    g_unlink(flash);
    g_unlink(data);
    g_unlink(clock);
}

static QTestState *start_ip53_context_migration_profile(
    const char *machine, const char *memory, unsigned int cpus,
    const char *reset_mode, const char *flash, const char *data,
    const char *clock, const char *board_file, const char *incoming)
{
    g_autofree char *board_option = board_file ?
        g_strdup_printf(",board-eeprom.0=%s", board_file) : g_strdup("");

    return qtest_initf("-M %s,nvram0=sgi-ds1742-data-io9,"
                       "nvram0-clock=sgi-ds1742-clock-io9%s -m %s -smp %u "
                       "-cpu R16000,"
                       "reset-mode=%s "
                       "-drive if=pflash,index=0,file=%s,format=raw "
                       "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                       "format=raw "
                       "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                       "format=raw -display none -S %s",
                       machine, board_option, memory, cpus, reset_mode,
                       flash, data, clock,
                       incoming ? incoming : "");
}

static void test_ip53_cpu_context_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-cpu-context-migrate-XXXXXX",
                                          &error);
    g_autofree char *flash = NULL, *data = NULL, *clock = NULL;
    g_autofree char *first_path = NULL, *same_path = NULL;
    g_autofree char *different_path = NULL;
    int fd;
    static const struct {
        const char *machine;
        const char *memory;
        unsigned int cpus;
        const char *reset_mode;
        const char *scache_bytes;
        uint32_t cpu_mhz;
        uint32_t firmware_word;
        const char *name;
        const char *part;
        const char *revision;
    } profiles[] = {
        { "origin350", "2G", 4, "0x009bad85", "0x400000", 700,
          0x589bad85, "IP53_4CPU", "030-1868-001", "-C" },
        { "onyx350,topology=onyx350-ip53", "8G", 4, "0x009caf85",
          "0x800000", 800, 0x549caf85, "IP53_4CPU", "030-2013-001",
          "-D" },
        { "tezro,topology=tezro-one-processor", "4G", 1, "0x009bad85",
          "0x400000", 700, 0x589bad85, NULL, NULL, NULL },
        { "tezro,topology=tezro-ip53", "4G", 4, "0x009bad85",
          "0x400000", 700, 0x589bad85, "IP53_4CPU", "030-1868-001", "-C" },
        { "tezro,topology=tezro-rack-ip53", "4G", 1, "0x009bad85",
          "0x400000", 700, 0x589bad85, NULL, NULL, NULL },
        { "onyx4,topology=onyx4", "8G", 4,
          "0x00edb385", "0x1000000", 1000, 0x4aedb385, "IP59_4CPU",
          "030-1989-003", "-C" },
    };

    g_assert_no_error(error);
    fd = g_file_open_tmp("sn1-l1-cpu-context-flash-XXXXXX", &flash, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16 * MiB), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-cpu-context-data-XXXXXX", &data, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 0x8000), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-cpu-context-clock-XXXXXX", &clock, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);

    for (unsigned int i = 0; i < ARRAY_SIZE(profiles); i++) {
        g_autofree char *socket = g_strdup_printf("%s/profile-%u.sock", dir,
                                                  i);
        g_autofree char *uri = g_strdup_printf("unix:%s", socket);
        uint8_t reply[160];
        QTestState *from, *to;

        from = start_ip53_context_migration_profile(
            profiles[i].machine, profiles[i].memory, profiles[i].cpus,
            profiles[i].reset_mode, flash, data,
            clock, NULL, "");
        to = start_ip53_context_migration_profile(
            profiles[i].machine, profiles[i].memory, profiles[i].cpus,
            profiles[i].reset_mode, flash, data,
            clock, NULL,
            "-incoming defer");
        qtest_sysbus_mmio_map(from, "/machine/node0/l1-uart", 0, BASE);
        qtest_sysbus_mmio_map(to, "/machine/node0/l1-uart", 0, BASE);
        assert_cpu_context_record(from, profiles[i].firmware_word,
                                  profiles[i].cpu_mhz, 200, profiles[i].name,
                                  profiles[i].part, profiles[i].revision,
                                  reply, sizeof(reply));
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        sgi_wait_migration(from, "completed");
        sgi_wait_migration(to, "completed");
        assert_cpu_context_record(to, profiles[i].firmware_word,
                                  profiles[i].cpu_mhz, 200, profiles[i].name,
                                  profiles[i].part, profiles[i].revision,
                                  reply, sizeof(reply));
        qtest_quit(to);
        qtest_quit(from);
        unlink(socket);
    }

    for (unsigned int i = 0; i < ARRAY_SIZE(profiles); i++) {
        const uint8_t raw[] = { 0x46, 0xba };
        const uint8_t different[] = { 0x46, 0xbb };
        g_autofree char *same_socket =
            g_strdup_printf("%s/raw-same-%u.sock", dir, i);
        g_autofree char *same_uri = g_strdup_printf("unix:%s", same_socket);
        g_autofree char *mismatch_socket =
            g_strdup_printf("%s/raw-mismatch-%u.sock", dir, i);
        g_autofree char *mismatch_uri =
            g_strdup_printf("unix:%s", mismatch_socket);
        QTestState *from, *to;
        int raw_fd;

        raw_fd = g_file_open_tmp("sn1-l1-context-board-a-XXXXXX",
                                 &first_path, &error);
        g_assert_no_error(error);
        g_assert_cmpint(close(raw_fd), ==, 0);
        raw_fd = g_file_open_tmp("sn1-l1-context-board-b-XXXXXX",
                                 &same_path, &error);
        g_assert_no_error(error);
        g_assert_cmpint(close(raw_fd), ==, 0);
        raw_fd = g_file_open_tmp("sn1-l1-context-board-c-XXXXXX",
                                 &different_path, &error);
        g_assert_no_error(error);
        g_assert_cmpint(close(raw_fd), ==, 0);
        g_assert_true(g_file_set_contents(first_path, (const char *)raw,
                                          sizeof(raw), &error));
        g_assert_no_error(error);
        g_assert_true(g_file_set_contents(same_path, (const char *)raw,
                                          sizeof(raw), &error));
        g_assert_no_error(error);
        g_assert_true(g_file_set_contents(different_path,
                                          (const char *)different,
                                          sizeof(different), &error));
        g_assert_no_error(error);

        from = start_ip53_context_migration_profile(
            profiles[i].machine, profiles[i].memory, profiles[i].cpus,
            profiles[i].reset_mode, flash, data,
            clock, first_path, "");
        to = start_ip53_context_migration_profile(
            profiles[i].machine, profiles[i].memory, profiles[i].cpus,
            profiles[i].reset_mode, flash, data,
            clock, same_path, "-incoming defer");
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", same_uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", same_uri);
        sgi_wait_migration(from, "completed");
        sgi_wait_migration(to, "completed");
        qtest_quit(to);
        qtest_quit(from);
        unlink(same_socket);

        from = start_ip53_context_migration_profile(
            profiles[i].machine, profiles[i].memory, profiles[i].cpus,
            profiles[i].reset_mode, flash, data,
            clock, first_path, "");
        to = start_ip53_context_migration_profile(
            profiles[i].machine, profiles[i].memory, profiles[i].cpus,
            profiles[i].reset_mode, flash, data,
            clock, different_path, "-incoming defer");
        qtest_set_expected_status(to, EXIT_FAILURE);
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}",
            mismatch_uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", mismatch_uri);
        qtest_wait_qemu(to);
        qtest_quit(to);
        qtest_quit(from);
        unlink(mismatch_socket);
        g_unlink(first_path);
        g_unlink(same_path);
        g_unlink(different_path);
        g_clear_pointer(&first_path, g_free);
        g_clear_pointer(&same_path, g_free);
        g_clear_pointer(&different_path, g_free);
    }

    g_unlink(flash);
    g_unlink(data);
    g_unlink(clock);
    g_unlink(first_path);
    g_unlink(same_path);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static QTestState *start_tezro_revision_profile(const char *incoming,
                                                const char *flash,
                                                const char *data,
                                                const char *clock)
{
    return qtest_initf("-M tezro,topology=tezro-one-processor,"
                       "nvram0=sgi-ds1742-data-io9,"
                       "nvram0-clock=sgi-ds1742-clock-io9 "
                       "-m 4G -smp 1 -cpu R16000,"
                       "reset-mode=0x009bad85"
                       " "
                       "-drive if=pflash,index=0,file=%s,format=raw "
                       "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                       "format=raw "
                       "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                       "format=raw -display none -S %s",
                       flash, data, clock, incoming);
}

static void test_machine_l1_revision_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn1-l1-tezro-revision-migrate-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    g_autofree char *flash = NULL, *data = NULL, *clock = NULL;
    QTestState *from, *to;
    int fd;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    fd = g_file_open_tmp("sn1-l1-tezro-migrate-flash-XXXXXX", &flash,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16 * MiB), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-tezro-migrate-data-XXXXXX", &data,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 0x8000), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-tezro-migrate-clock-XXXXXX", &clock,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);

    from = start_tezro_revision_profile("", flash, data, clock);
    to = start_tezro_revision_profile("-incoming defer", flash, data, clock);
    qtest_sysbus_mmio_map(from, "/machine/node0/l1-uart", 0, BASE);
    qtest_sysbus_mmio_map(to, "/machine/node0/l1-uart", 0, BASE);
    assert_l1_revision(from, 1, 48, 1);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    assert_l1_revision(to, 1, 48, 1);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_unlink(flash);
    g_unlink(data);
    g_unlink(clock);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_machine_port_speed_profiles(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *flash = NULL, *prom = NULL;
    g_autofree char *data = NULL, *clock = NULL;
    QTestState *s;
    static const struct {
        const char *machine;
        const char *memory;
        unsigned int cpus;
        const char *reset_mode;
        const char *scache_bytes;
        uint32_t first;
        uint32_t brick_type;
        bool irouter_compat;
        bool ds1742;
    } profiles[] = {
        { "origin350", "2G", 4, "0x009bad85", "0x400000", 1,
          0x37, true },
        { "onyx350,topology=onyx350-ip53", "8G", 4,
          "0x009caf85", "0x800000", 1, 0x38, true },
        { "tezro,topology=tezro-one-processor", "4G", 1,
          "0x009bad85", "0x400000", 1, 0x39, true },
        { "tezro,topology=tezro-ip53", "4G", 4,
          "0x009bad85", "0x400000", 1, 0x39, true },
        { "tezro,topology=tezro-rack-ip53", "4G", 1,
          "0x009bad85", "0x400000", 1, 0x51, true },
        { "onyx4,topology=onyx4", "8G", 4,
          "0x00edb385", "0x1000000", 1, 0x37, true },
    };
    int fd;

    fd = g_file_open_tmp("sn1-l1-ip53-flash-XXXXXX", &flash, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16 * MiB), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-ip45-prom-XXXXXX", &prom, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, PROM_SIZE), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-ip53-data-XXXXXX", &data, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 0x8000), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-l1-ip53-clock-XXXXXX", &clock, &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, 16), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);

    for (unsigned int i = 0; i < G_N_ELEMENTS(profiles); i++) {
        const char *storage_options = profiles[i].ds1742 ? "" :
            ",nvram0=sgi-ds1742-data-io9,"
            "nvram0-clock=sgi-ds1742-clock-io9";
        fd = open(data, O_WRONLY | O_TRUNC);
        g_assert_cmpint(fd, >=, 0);
        g_assert_cmpint(ftruncate(fd, profiles[i].ds1742 ? 0x800 :
                                  0x8000), ==, 0);
        g_assert_cmpint(close(fd), ==, 0);
        s = qtest_initf("-M %s%s -m %s -smp %u "
                        "-cpu R16000,"
                        "reset-mode=%s "
                        "-drive if=pflash,index=0,file=%s,format=raw "
                        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                        "format=raw "
                        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,"
                        "format=raw -display none -S",
                        profiles[i].machine, storage_options,
                        profiles[i].memory,
                        profiles[i].cpus,
                        profiles[i].reset_mode,
                        flash, data, clock);
        assert_machine_irouter_brick(s, profiles[i].irouter_compat,
                                     profiles[i].brick_type);
        assert_machine_port_speed(s, profiles[i].first);
        qtest_quit(s);
    }

    s = qtest_initf("-M origin300 -cpu R14000 -smp 2 -m 512M "
                    "-bios %s -S", prom);
    assert_machine_irouter_brick(s, false, 0x34);
    assert_machine_port_speed(s, 0);
    qtest_quit(s);
    g_unlink(flash);
    g_unlink(prom);
    g_unlink(data);
    g_unlink(clock);
}

/*
 * An ip34 controller has no stored type of its own: the machine supplies
 * the catalogue's code. Without one the identity request is an error,
 * never an implicit reply.
 */
static void test_ip34_identity_needs_supplied_type(void)
{
    uint8_t reply[131];
    QTestState *s = qtest_init("-M none -cpu R10000 -S -device sgi-l1,"
                               "id=l1c,brick-type=ip34" UART);

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    g_assert_cmpuint(general(s, 0x0003, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    qtest_quit(s);

    s = qtest_init("-M none -cpu R10000 -S -device sgi-l1,id=l1c,"
                   "brick-type=ip34,brick-type-code=0x41" UART);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    g_assert_cmpuint(general(s, 0x0003, NULL, 0, 0, reply), ==, 16);
    g_assert_cmphex(reply[15], ==, 0x41);
    qtest_quit(s);
}

static void fuel_mac_checksum(uint8_t *image)
{
    unsigned sum = 0;

    image[32] = 0;
    image[0] = 0;
    for (unsigned i = 32; i < 32 + image[33] * 8; i++) {
        sum += image[i];
    }
    image[32] = -sum;
    sum = 0;
    for (unsigned i = 0; i < 8; i++) {
        sum += image[i];
    }
    image[0] = -sum;
}

static void fuel_mac_reject(const char *path, const uint8_t *image,
                            size_t length)
{
    GError *error = NULL;

    g_assert_true(g_file_set_contents(path, (const char *)image, length,
                                      &error));
    g_assert_no_error(error);
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*Fuel MAC EEPROM record is malformed*");
}

/* A MAC EEPROM image whose checked field holds the twelve digits. */
static void fuel_mac_image(uint8_t *image, const char *mac)
{
    image[3] = 4;
    image[33] = 16;
    image[39] = 4;
    memcpy(image + 40, "MAC ", 4);
    image[44] = 1;
    image[45] = 'X';
    image[46] = 1;
    image[47] = 'Y';
    image[49] = 1;
    image[50] = 'Z';
    image[53] = 1;
    image[54] = 'Q';
    image[70] = 12;
    memcpy(image + 71, mac, 12);
    fuel_mac_checksum(image);
}

static void test_fuel_mac_eeprom(void)
{
    static const char mac[] = "02A1B2C3D4E5";
    uint8_t image[513] = { 0 }, reply[131];
    g_autofree char *path = NULL;
    GError *error = NULL;
    QTestState *s;
    int fd;

    if (g_test_subprocess()) {
        qtest_initf("-M none -cpu R10000 -S -device "
                    "sgi-l1,id=l1c,fuel-mac-eeprom=%s",
                    g_getenv("L1_FUEL_MAC_PATH"));
        return;
    }
    fd = g_file_open_tmp("l1-fuel-mac-XXXXXX.bin", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    fuel_mac_image(image, mac);
    g_assert_true(g_file_set_contents(path, (char *)image, 512, &error));
    g_assert_no_error(error);
    s = qtest_initf("-M none -cpu R10000 -S -device "
                    "sgi-l1,id=l1c,fuel-mac-eeprom=%s" UART, path);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    g_assert_cmpuint(general(s, 8, NULL, 0, 0, reply), ==, 20);
    g_assert_cmpmem(reply + 7, 12, mac, 12);
    qtest_quit(s);

    g_setenv("L1_FUEL_MAC_PATH", path, true);
    fuel_mac_reject(path, image, 0);
    fuel_mac_reject(path, image, 511);
    image[512] = 0xa5;
    fuel_mac_reject(path, image, sizeof(image));
    image[71] = 'G';
    fuel_mac_checksum(image);
    fuel_mac_reject(path, image, 512);
    image[71] = '0';
    image[39] = 63;
    image[33] = 8;
    fuel_mac_checksum(image);
    fuel_mac_reject(path, image, 512);
    image[39] = 4;
    image[33] = 60;
    fuel_mac_checksum(image);
    fuel_mac_reject(path, image, 512);
    image[33] = 16;
    fuel_mac_checksum(image);
    image[0]++;
    fuel_mac_reject(path, image, 512);
    g_assert_cmpint(unlink(path), ==, 0);
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*Fuel MAC EEPROM:*");
    g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*Fuel MAC EEPROM:*");
    g_assert_cmpint(g_rmdir(path), ==, 0);
    g_unsetenv("L1_FUEL_MAC_PATH");
}

static QTestState *start_identity_args(const char *properties,
                                       const char *suffix)
{
    QTestState *s = qtest_initf("-M none -cpu R10000 -S "
                                "-device sgi-l1,id=l1c,%s%s" UART,
                                properties, suffix);

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    return s;
}

static QTestState *start_identity(const char *properties)
{
    return start_identity_args(properties, "");
}

static void expect_area(QTestState *s, unsigned component, unsigned area,
                        const uint8_t *expected, size_t length)
{
    uint8_t reply[131];

    g_assert_cmpuint(eeprom_read(s, component, area, 0, length, reply), ==,
                     12 + length);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmphex(reply[11], ==, 0x80 | length);
    g_assert_cmpmem(reply + 12, length, expected, length);
    /* Nothing follows the area. */
    g_assert_cmpuint(eeprom_read(s, component, area, length, 1, reply), ==,
                     6);
    g_assert_cmphex(reply[4], ==, 0x97);
}

static void expect_area_absent(QTestState *s, unsigned component,
                               unsigned area)
{
    uint8_t reply[131];

    g_assert_cmpuint(eeprom_read(s, component, area, 0, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
}

/*
 * Without raw files the controller builds the node and IO8 chassis and
 * board areas byte for byte as the launcher's Python encoders did.
 */
static void test_identity_defaults(void)
{
    static const struct {
        const char *properties;
        const uint8_t *node;
        const uint8_t *io8;
    } cases[] = {
        { "node-board-name=IP45_2CPU,node-board-part=030-1780-001,"
          "node-board-revision=-C,mac=08:00:69:12:34:56,"
          "mac-record=io8-board",
          expected_node_board_2cpu, expected_io8_board_default },
        { "node-board-name=IP45_4CPU,node-board-part=030-1779-001,"
          "node-board-revision=-C,mac=08:00:69:12:34:57,"
          "mac-record=io8-board",
          expected_node_board_4cpu, expected_io8_board_default_next },
        { "node-board-name=IP45_2CPU,node-board-part=030-1780-001,"
          "node-board-revision=-C,mac=02:00:5d:aa:bb:cc,"
          "mac-record=io8-board",
          expected_node_board_2cpu, expected_io8_board_custom },
        { "node-board-name=IP45_4CPU,node-board-part=030-1779-001,"
          "node-board-revision=-C,mac=02:00:5D:AA:BB:CD,"
          "mac-record=io8-board",
          expected_node_board_4cpu, expected_io8_board_custom_next },
    };

    G_STATIC_ASSERT(sizeof(expected_node_board_2cpu) == 72);
    G_STATIC_ASSERT(sizeof(expected_node_board_4cpu) == 72);
    G_STATIC_ASSERT(sizeof(expected_io8_board_default) == 80);
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *s = start_identity(cases[i].properties);

        for (unsigned reset = 0; reset < 2; reset++) {
            expect_area(s, 0, 1, expected_chassis, sizeof(expected_chassis));
            expect_area(s, 0, 2, cases[i].node, 72);
            expect_area(s, 1, 1, expected_chassis, sizeof(expected_chassis));
            expect_area(s, 1, 2, cases[i].io8, 80);
            /* No memory record is invented. */
            expect_area_absent(s, 0, 4);
            expect_area_absent(s, 2, 2);
            qtest_system_reset(s);
        }
        qtest_quit(s);
    }

    /* Each record is independent: a node identity alone builds no IO8. */
    {
        QTestState *s = start_identity(
            "node-board-name=IP45_2CPU,node-board-part=030-1780-001,"
            "node-board-revision=-C");

        expect_area(s, 0, 2, expected_node_board_2cpu, 72);
        expect_area_absent(s, 1, 1);
        expect_area_absent(s, 1, 2);
        qtest_quit(s);
    }
    {
        QTestState *s = start_identity("mac=08:00:69:12:34:56,"
                                       "mac-record=io8-board");

        expect_area_absent(s, 0, 1);
        expect_area_absent(s, 0, 2);
        expect_area(s, 1, 2, expected_io8_board_default, 80);
        qtest_quit(s);
    }
}

/*
 * Each node's board areas carry their own instance, so a second chassis's
 * serials read "EMUN01" and "EMUI01" where the first's read "EMUN00" and
 * "EMUI00". The serial sits at the same offset in both areas' layout: the
 * text after the manufacturer and the name, here bytes 27-32 of the node
 * area and 21-26 of the IO8's.
 */
static void test_identity_index_names_the_node(void)
{
    QTestState *s = start_identity(
        "node-board-name=IP45_2CPU,node-board-part=030-1780-001,"
        "node-board-revision=-C,mac=08:00:69:12:34:57,"
        "mac-record=io8-board,identity-index=1");
    uint8_t node[72], io8[80];
    uint8_t reply[131];
    uint8_t sum = 0;

    g_assert_cmpuint(eeprom_read(s, 0, 2, 0, sizeof(node), reply), ==,
                     12 + sizeof(node));
    memcpy(node, reply + 12, sizeof(node));
    g_assert_cmpuint(eeprom_read(s, 1, 2, 0, sizeof(io8), reply), ==,
                     12 + sizeof(io8));
    memcpy(io8, reply + 12, sizeof(io8));

    g_assert_cmphex(node[26], ==, 0xc6);
    g_assert_cmpmem(node + 27, 6, "EMUN01", 6);
    g_assert_cmphex(io8[20], ==, 0xc6);
    g_assert_cmpmem(io8 + 21, 6, "EMUI01", 6);
    /* Apart from the serial and the checksum, the areas are instance 0's. */
    g_assert_cmpmem(node, 27, expected_node_board_2cpu, 27);
    g_assert_cmpmem(node + 33, 38, expected_node_board_2cpu + 33, 38);
    g_assert_cmpmem(io8 + 27, 52, expected_io8_board_default_next + 27, 52);
    for (size_t i = 0; i < sizeof(node); i++) {
        sum += node[i];
    }
    g_assert_cmphex(sum, ==, 0);
    for (size_t i = 0; i < sizeof(io8); i++) {
        sum += io8[i];
    }
    g_assert_cmphex(sum, ==, 0);
    qtest_quit(s);
}

/* An instance past the two-digit serial is refused. */
static void test_identity_index_bound(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr("*identity-index must be 0 to 99*");
        return;
    }
    s = qtest_init("-M none -cpu R10000 -S "
                   "-device sgi-l1,id=l1c,identity-index=100" UART);
    qtest_quit(s);
}

/* A raw file still replaces the synthetic area it names, and only that. */
static void test_identity_raw_override(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-identity-XXXXXX", &error);
    g_autofree char *board_path = NULL;
    uint8_t board[24];
    QTestState *s;

    g_assert_no_error(error);
    /* Synthetic bytes owned by this test, summing to zero. */
    memset(board, 0x5a, sizeof(board));
    board[sizeof(board) - 1] = 0xea;
    board_path = g_build_filename(dir, "node-board.bin", NULL);
    g_assert_true(g_file_set_contents(board_path, (char *)board,
                                      sizeof(board), &error));
    g_assert_no_error(error);

    s = qtest_initf("-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
                    "\"id\":\"l1c\",\"node-board-name\":\"IP45_2CPU\","
                    "\"node-board-part\":\"030-1780-001\","
                    "\"node-board-revision\":\"-C\","
                    "\"mac\":\"08:00:69:12:34:56\","
                    "\"mac-record\":\"io8-board\","
                    "\"board-eeprom\":[\"%s\",\"\"]}' "
                    "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
                    "\"controller\":\"l1c\"}'", board_path);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    expect_area(s, 0, 1, expected_chassis, sizeof(expected_chassis));
    expect_area(s, 0, 2, board, sizeof(board));
    expect_area(s, 1, 1, expected_chassis, sizeof(expected_chassis));
    expect_area(s, 1, 2, expected_io8_board_default, 80);
    qtest_quit(s);

    g_assert_cmpint(g_unlink(board_path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* The Fuel-family MAC text the firmware serves through request 0x0008. */
static void test_identity_mac_text(void)
{
    uint8_t reply[131];
    QTestState *s;

    s = start_identity("mac=02:a1:b2:c3:d4:e5,mac-record=mac-text");
    g_assert_cmpuint(general(s, 8, NULL, 0, 0, reply), ==, 20);
    g_assert_cmpmem(reply + 7, 12, "02A1B2C3D4E5", 12);
    /* It carries no EEPROM area of its own. */
    expect_area_absent(s, 0, 2);
    expect_area_absent(s, 1, 2);
    qtest_quit(s);

    /* Without a record kind the controller has no MAC text. */
    s = start();
    g_assert_cmpuint(general(s, 8, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x98);
    qtest_quit(s);
}

/*
 * A Fuel system board's node and logic-board areas, written out by hand
 * from the board-area field layout: placeholder manufacturer, the marked
 * synthetic serial "EMUN00" in both, since the two areas describe one
 * board, IP34 030-1707-003 -G, then for component 1 the station address
 * digits where the IO8 keeps them.
 */
static const uint8_t expected_system_node_board[72] = {
    0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0xc9, 0x53,
    0x59, 0x4e, 0x54, 0x48, 0x45, 0x54, 0x49, 0x43,
    0xc4, 0x49, 0x50, 0x33, 0x34, 0xc6, 0x45, 0x4d,
    0x55, 0x4e, 0x30, 0x30, 0xcc, 0x30, 0x33, 0x30,
    0x2d, 0x31, 0x37, 0x30, 0x37, 0x2d, 0x30, 0x30,
    0x33, 0x00, 0xc2, 0x2d, 0x47, 0x01, 0x00, 0xc2,
    0x30, 0x30, 0x04, 0x00, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x00, 0xc1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13,
};

static const uint8_t expected_system_logic_board[80] = {
    0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0xc9, 0x53,
    0x59, 0x4e, 0x54, 0x48, 0x45, 0x54, 0x49, 0x43,
    0xc4, 0x49, 0x50, 0x33, 0x34, 0xc6, 0x45, 0x4d,
    0x55, 0x4e, 0x30, 0x30, 0xcc, 0x30, 0x33, 0x30,
    0x2d, 0x31, 0x37, 0x30, 0x37, 0x2d, 0x30, 0x30,
    0x33, 0x00, 0xc2, 0x2d, 0x47, 0x01, 0x00, 0xc2,
    0x30, 0x30, 0x04, 0x00, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x00, 0xcc, 0x30, 0x32, 0x41, 0x31, 0x42, 0x32,
    0x43, 0x33, 0x44, 0x34, 0x45, 0x35, 0xc1, 0x96,
};

/*
 * A system board answers as component 0 and, with the station address, as
 * component 1, and still serves the address as request-0x0008 text.
 */
static void test_identity_system_board(void)
{
    uint8_t reply[131];
    QTestState *s = start_identity(
        "node-board-name=IP34,node-board-part=030-1707-003,"
        "node-board-revision=-G,mac=02:a1:b2:c3:d4:e5,"
        "mac-record=system-board");

    for (unsigned reset = 0; reset < 2; reset++) {
        expect_area(s, 0, 1, expected_chassis, sizeof(expected_chassis));
        expect_area(s, 0, 2, expected_system_node_board,
                    sizeof(expected_system_node_board));
        expect_area(s, 1, 1, expected_chassis, sizeof(expected_chassis));
        expect_area(s, 1, 2, expected_system_logic_board,
                    sizeof(expected_system_logic_board));
        expect_area_absent(s, 0, 4);
        expect_area_absent(s, 2, 2);
        g_assert_cmpuint(general(s, 8, NULL, 0, 0, reply), ==, 20);
        g_assert_cmpmem(reply + 7, 12, "02A1B2C3D4E5", 12);
        qtest_system_reset(s);
    }
    qtest_quit(s);
}

/*
 * board-serial, which the machine sets from the identity seed, replaces the
 * instance-numbered "EMUN00" in both areas of the one system board and
 * nothing else in them but the checksum.
 */
static void test_identity_system_board_serial_property(void)
{
    QTestState *s = start_identity(
        "node-board-name=IP34,node-board-part=030-1707-003,"
        "node-board-revision=-G,mac=02:a1:b2:c3:d4:e5,"
        "mac-record=system-board,board-serial=EMUNEF");
    const uint8_t *expected[] = { expected_system_node_board,
                                  expected_system_logic_board };
    const size_t sizes[] = { sizeof(expected_system_node_board),
                             sizeof(expected_system_logic_board) };

    for (unsigned component = 0; component < 2; component++) {
        uint8_t area[80], reply[131];
        uint8_t sum = 0;

        g_assert_cmpuint(eeprom_read(s, component, 2, 0, sizes[component],
                                     reply), ==, 12 + sizes[component]);
        memcpy(area, reply + 12, sizes[component]);
        g_assert_cmpmem(area + 22, 6, "EMUNEF", 6);
        g_assert_cmpmem(area, 22, expected[component], 22);
        g_assert_cmpmem(area + 28, sizes[component] - 29,
                        expected[component] + 28, sizes[component] - 29);
        for (size_t i = 0; i < sizes[component]; i++) {
            sum += area[i];
        }
        g_assert_cmphex(sum, ==, 0);
    }
    qtest_quit(s);
}

/*
 * A raw MAC EEPROM's address goes into the component 1 area, over mac=; a
 * raw board area replaces the synthetic one it names, and only that one.
 */
static void test_identity_system_board_overrides(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-system-XXXXXX", &error);
    g_autofree char *mac_path = NULL, *board_path = NULL;
    uint8_t image[512] = { 0 }, board[24], reply[131];
    QTestState *s;

    g_assert_no_error(error);
    fuel_mac_image(image, "02A1B2C3D4E5");
    mac_path = g_build_filename(dir, "mac.bin", NULL);
    g_assert_true(g_file_set_contents(mac_path, (char *)image,
                                      sizeof(image), &error));
    g_assert_no_error(error);
    s = start_identity_args(
        "node-board-name=IP34,node-board-part=030-1707-003,"
        "node-board-revision=-G,mac=02:00:00:00:00:01,"
        "mac-record=system-board,fuel-mac-eeprom=", mac_path);
    expect_area(s, 1, 2, expected_system_logic_board,
                sizeof(expected_system_logic_board));
    g_assert_cmpuint(general(s, 8, NULL, 0, 0, reply), ==, 20);
    g_assert_cmpmem(reply + 7, 12, "02A1B2C3D4E5", 12);
    qtest_quit(s);

    /* Synthetic bytes owned by this test, summing to zero. */
    memset(board, 0x5a, sizeof(board));
    board[sizeof(board) - 1] = 0xea;
    board_path = g_build_filename(dir, "logic-board.bin", NULL);
    g_assert_true(g_file_set_contents(board_path, (char *)board,
                                      sizeof(board), &error));
    g_assert_no_error(error);
    s = qtest_initf("-M none -cpu R10000 -S -device '{\"driver\":\"sgi-l1\","
                    "\"id\":\"l1c\",\"node-board-name\":\"IP34\","
                    "\"node-board-part\":\"030-1707-003\","
                    "\"node-board-revision\":\"-G\","
                    "\"mac\":\"02:a1:b2:c3:d4:e5\","
                    "\"mac-record\":\"system-board\","
                    "\"board-eeprom\":[\"\",\"%s\"]}' "
                    "-device '{\"driver\":\"sgi-l1-uart\",\"id\":\"l1\","
                    "\"controller\":\"l1c\"}'", board_path);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    expect_area(s, 0, 2, expected_system_node_board,
                sizeof(expected_system_node_board));
    expect_area(s, 1, 1, expected_chassis, sizeof(expected_chassis));
    expect_area(s, 1, 2, board, sizeof(board));
    qtest_quit(s);

    g_assert_cmpint(g_unlink(mac_path), ==, 0);
    g_assert_cmpint(g_unlink(board_path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_identity_rejects(void)
{
    static const struct {
        const char *properties;
        const char *message;
    } cases[] = {
        { "mac=02:00:00:00:00:01", "*L1 mac needs a mac-record*" },
        { "mac=02:00:00:00:00:01,mac-record=other",
          "*L1 mac-record must be io8-board, mac-text or system-board*" },
        { "mac=02:00:00:00:00:01,mac-record=system-board",
          "*L1 system-board mac-record needs a node board identity*" },
        { "node-board-name=IP34,node-board-part=030-1707-003,"
          "node-board-revision=-G,mac-record=system-board",
          "*L1 mac-record needs a mac*" },
        { "mac-record=io8-board", "*L1 mac-record needs a mac*" },
        { "mac-record=mac-text", "*L1 mac-record needs a mac*" },
        { "mac=03:00:00:00:00:01,mac-record=io8-board",
          "*L1 mac must be a nonzero unicast address*" },
        { "mac=00:00:00:00:00:00,mac-record=io8-board",
          "*L1 mac must be a nonzero unicast address*" },
        { "mac=02:00:00:00:00,mac-record=io8-board",
          "*L1 mac must be a nonzero unicast address*" },
        { "node-board-name=IP45_2CPU,node-board-part=030-1780-001",
          "*L1 node board identity needs a name, part and revision*" },
        { "node-board-name=0123456789012345678901234567890123456789"
          "012345678901234567890123,node-board-part=x,"
          "node-board-revision=x",
          "*L1 node board identity field is too long*" },
        { "mac=02:00:00:00:00:01,mac-record=mac-text,system-serial=S1",
          "*L1 MAC text and system-serial conflict*" },
        { "brick-type=pci-expansion,mac=02:00:00:00:00:01,"
          "mac-record=io8-board",
          "*L1 expansion profile has no node identity*" },
    };

    if (g_test_subprocess()) {
        qtest_initf("-M none -cpu R10000 -S -device sgi-l1,id=l1c,%s",
                    g_getenv("L1_IDENTITY_PROPERTIES"));
        return;
    }
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_setenv("L1_IDENTITY_PROPERTIES", cases[i].properties, true);
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr(cases[i].message);
    }
    g_unsetenv("L1_IDENTITY_PROPERTIES");
}

/*
 * A synthetic board serial must survive either local task-6 route unchanged.
 */
static void test_brick_serial(void)
{
    QTestState *s = qtest_init("-M none -cpu R10000 -S "
                               "-device sgi-l1,id=l1c,rack=1,bay=1,"
                               "brick-serial=T4ST42" UART);
    uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 4, 0 };
    const uint32_t addresses[] = { 0x0ffff006, 0x00041006 };
    /* RFC 1662 reflected FCS: 0xffff seed, complement, low byte first. */
    const uint8_t wire[] = { 0x7e, 0x30, 0, 0, 0, 0, 1, 1,
                             'T', '4', 'S', 'T', '4', '2', 0,
                             0x0c, 0x73, 0x7e };

    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        set_destination(request, addresses[i]);
        send_frame(s, request, sizeof(request), false);
        expect_wire(s, wire, sizeof(wire));
    }
    qtest_quit(s);
}

/*
 * Action and setting requests answer the fieldless success, or their error.
 */
static void test_general_actions(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", "-no-shutdown " RTC);
    uint8_t reply[131], args[10];

    console_expect(fd, POWERING ENTER_CPU0);
    qtest_irq_intercept_out_named(s, L1, "node-reset");
    /* 0x1009 front-panel control: two ints, selector at most 2. */
    integer(args, 1);
    integer(args + 5, 1);
    g_assert_cmpuint(general(s, 0x1009, args, 10, 2, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    integer(args + 5, 3);
    g_assert_cmpuint(general(s, 0x1009, args, 10, 2, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x97);
    g_assert_cmpuint(general(s, 0x1009, args, 5, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    /* 0x100b PROM version: exactly three ints; 0x100c: exactly two. */
    integer(args, 6);
    integer(args + 5, 210);
    g_assert_cmpuint(general(s, 0x100b, args, 10, 2, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    {
        uint8_t three[15];

        integer(three, 6);
        integer(three + 5, 210);
        integer(three + 10, 3);
        g_assert_cmpuint(general(s, 0x100b, three, 15, 3, reply), ==, 6);
        g_assert_cmphex(reply[4], ==, 0);
        console_send(fd, "\024log\r");
        console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                           STAMP "auto power up initiated\r\n"
                           STAMP "power up (COMMAND)\r\n"
                           STAMP "N0: PROM 6.d2 (PR 3)\r\n" RETURN_CPU0);
    }
    g_assert_cmpuint(general(s, 0x100c, args, 10, 2, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_cmpuint(general(s, 0x100c, args, 5, 1, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    /* 0x1007 then 0x100a: the registration is cleared. */
    integer(args, 23);
    g_assert_cmpuint(general(s, 0x1007, args, 5, 1, reply), ==, 6);
    g_assert_cmpuint(general(s, 0x100a, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    {
        g_autoptr(QDict) result = qtest_qmp(s,
            "{'execute':'qom-get','arguments':"
            "{'path':%s,'property':'event-subchannel'}}", L1);
        g_assert_cmpint(qdict_get_int(result, "return"), ==, 0);
    }
    /* 0x2007, 0x2008: not on this brick type. */
    g_assert_cmpuint(general(s, 0x2007, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x94);
    /* 0x2002 to 0x2004: PCI slot operations, minus 100 without a handler. */
    integer(args, 0);
    integer(args + 5, 0xff);
    g_assert_cmpuint(general(s, 0x2002, args, 10, 2, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0x9c);
    /*
     * 0x2001 resets the node, logged as OS. Its reply is queued and then cut
     * off by the reset it triggers, as the contract records; the window comes
     * back empty.
     */
    {
        uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x20, 0x01, 0 };

        send_frame(s, request, sizeof(request), false);
    }
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 1);
    g_assert_cmpuint(general(s, 0x000f, NULL, 0, 0, reply), ==, 16);
    g_assert_cmphex(reply[10], ==, 3);
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "N0: PROM 6.d2 (PR 3)\r\n"
                       STAMP "reset (OS)\r\n" RETURN_CPU0);
    /* 0x2006 while on: a power cycle, down then up, both logged as OS. */
    {
        uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x20, 0x06, 0 };

        send_frame(s, request, sizeof(request), false);
    }
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    wait_running(s);
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "N0: PROM 6.d2 (PR 3)\r\n"
                       STAMP "reset (OS)\r\n"
                       STAMP "power down (OS)\r\n"
                       STAMP "power up (OS)\r\n" RETURN_CPU0);
    /* 0x2005 powers the node off: success first, then the shutdown. */
    g_assert_cmpuint(general(s, 0x2005, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    assert_display(s, "Powered Down");
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "N0: PROM 6.d2 (PR 3)\r\n"
                       STAMP "reset (OS)\r\n"
                       STAMP "power down (OS)\r\n"
                       STAMP "power up (OS)\r\n"
                       STAMP "power down (OS)\r\n" PROMPT);
    /*
     * 0x2006 power-cycles: from off it is a power-up, whose reset cuts off
     * the reply the way 0x2001's does.
     */
    console_send(fd, "\004");
    console_expect(fd, ENTER_CPU0);
    {
        uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x20, 0x06, 0 };

        send_frame(s, request, sizeof(request), false);
    }
    /*
     * Nobody escaped, so the guest's power-up prints the locked-state form.
     */
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    wait_running(s);
    assert_display(s, "Powered Up");
    qtest_quit(s);
    close(fd);
}

/* 0x2006 power-cycles a running node without shutting down QEMU. */
static void test_power_cycle(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", RTC);
    const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x20, 0x06, 0 };

    console_expect(fd, POWERING ENTER_CPU0);
    send_frame(s, request, sizeof(request), false);
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    wait_running(s);
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "power down (OS)\r\n"
                       STAMP "power up (OS)\r\n" RETURN_CPU0);
    qtest_quit(s);
    close(fd);
}

/*
 * Power requests made while off neither shut down QEMU nor power down again.
 */
static void test_power_requests_off(void)
{
    int fd;
    QTestState *s = console_start(&fd, ",auto-power=off", RTC);
    uint8_t reply[131];
    const uint8_t cycle[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0x20, 0x06, 0 };

    qtest_irq_intercept_out_named(s, L1, "node-power");
    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 0);

    /* 0x2005 still succeeds, but changes nothing while power is off. */
    g_assert_cmpuint(general(s, 0x2005, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    g_assert_false(qtest_get_irq(s, 0));
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 0);
    assert_display(s, "L1 running");
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n" PROMPT);

    /* 0x2006 powers up, resets and resumes, with no power-down action. */
    console_send(fd, "\004");
    console_expect(fd, ENTER_CPU0);
    send_frame(s, cycle, sizeof(cycle), false);
    console_expect(fd, PROMPT "\r\n" ENTER_CPU0);
    qtest_qmp_eventwait(s, "RESET");
    wait_running(s);
    g_assert_true(qtest_get_irq(s, 0));
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 1);
    assert_display(s, "Powered Up");
    console_send(fd, "\024log\r");
    console_expect(fd, ESCAPE STAMP "L1 booting\r\n"
                       STAMP "power up (OS)\r\n" RETURN_CPU0);
    qtest_quit(s);
    close(fd);
}

/* 0x4002 restarts the controller and logs the request. */
static void test_reboot_request(void)
{
    int fd;
    QTestState *s = console_start(&fd, "", RTC);
    uint8_t reply[131];

    console_expect(fd, POWERING ENTER_CPU0);
    console_send(fd, "\024display 2 gone\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    g_assert_cmpuint(general(s, 0x4002, NULL, 0, 0, reply), ==, 6);
    g_assert_cmphex(reply[4], ==, 0);
    console_send(fd, "\r");
    console_expect(fd, PROMPT);
    assert_display(s, "L1 running");
    console_send(fd, "log\r");
    console_expect(fd, STAMP "L1 booting\r\n"
                       STAMP "auto power up initiated\r\n"
                       STAMP "power up (COMMAND)\r\n"
                       STAMP "L1REQ_REBOOT requested...\r\n"
                       STAMP "L1 booting\r\n" PROMPT);
    qtest_quit(s);
    close(fd);
}

/*
 * Only a brick whose type letter is 9, A or Q defers its first power-off
 * request, and only with an event subchannel registered (established by the
 * firmware): it sends the 0x8000 event and the second request acts. The
 * power-down also clears the registered subchannel.
 */
static void power_down_event(const char *props)
{
    int fd;
    QTestState *s = console_start(&fd, props, "-no-shutdown " RTC);
    uint8_t reply[131], args[5];
    /* Source: rack 1 in bits 27:18, bay 1 in 17:12, task 4. */
    const uint8_t event_head[] = { 0x40 | 23, 0, 4, 0x10, 4, 0, 0, 0x80, 0, 2,
                                   0, 0, 0, 0, 0, 1 };
    const char *expected_text = "\r\n" ID " ATTN: Power Down: issue 'pwr d' "
                                "again to immediately power down.\r\n";

    console_expect(fd, POWERING ENTER_CPU0);
    integer(args, 23);
    g_assert_cmpuint(general(s, 0x1007, args, 5, 1, reply), ==, 6);
    console_send(fd, "\024power down\r");
    console_expect(fd, ESCAPE RETURN_CPU0);
    g_assert_cmpuint(receive(s, reply), ==,
                     sizeof(event_head) + strlen(expected_text) + 1);
    g_assert_cmpmem(reply, sizeof(event_head), event_head, sizeof(event_head));
    g_assert_cmpstr((char *)reply + sizeof(event_head), ==, expected_text);
    assert_display(s, "Powered Up");
    console_send(fd, "\024power down\r");
    console_expect(fd, ESCAPE PROMPT);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    assert_display(s, "Powered Down");
    qtest_quit(s);
    close(fd);
}

static void test_power_down_event(void)
{
    /* The letters 9, A and Q. */
    power_down_event(",brick-type-code=57");
    power_down_event(",brick-type-code=65");
    power_down_event(",brick-type-code=81");
}

/*
 * Any other letter, the default Origin 300 one and the C-brick and I-brick
 * letters among them, never defers, with a registered event subchannel: the
 * first request acts, no event is sent, and the power-down clears the
 * registration so a later request needs a new one.
 */
static void power_down_no_event(const char *props)
{
    int fd;
    QTestState *s = console_start(&fd, props, "-no-shutdown " RTC);
    uint8_t reply[131], args[5];
    QDict *reply_dict;

    console_expect(fd, POWERING ENTER_CPU0);
    integer(args, 23);
    g_assert_cmpuint(general(s, 0x1007, args, 5, 1, reply), ==, 6);
    console_send(fd, "\024power down\r");
    console_expect(fd, ESCAPE PROMPT);
    qtest_qmp_eventwait(s, "SHUTDOWN");
    assert_display(s, "Powered Down");
    reply_dict = qtest_qmp(s, "{'execute':'qom-get','arguments':"
        "{'path':%s,'property':'event-subchannel'}}", L1);
    g_assert_cmpint(qdict_get_int(reply_dict, "return"), ==, 0);
    qobject_unref(reply_dict);
    qtest_quit(s);
    close(fd);
}

static void test_power_down_no_event(void)
{
    power_down_no_event("");
    /* 'C' and 'I'. */
    power_down_no_event(",brick-type-code=67");
    power_down_no_event(",brick-type-code=73");
}

#define DEFAULT_STATE "config=1,ep0=2,out1=1,in2=2"
#define DEVICE_HEX "12010001ffff00405e063412000101020301"
#define TREE_HEX "09022000010104600009040000020000ff05" \
                 "0705010240000007058202400000"

static QDict *set(QTestState *s, const char *property, const char *value)
{
    return qtest_qmp(s, "{'execute':'qom-set','arguments':"
                       "{'path':%s,'property':%s,'value':%s}}",
                       L1, property, value);
}

static char *get(QTestState *s, const char *property)
{
    g_autoptr(QDict) reply = qtest_qmp(s,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        L1, property);

    g_assert_true(qdict_haskey(reply, "return"));
    return g_strdup(qdict_get_str(reply, "return"));
}

static void expect_set(QTestState *s, const char *property,
                       const char *value, bool success)
{
    g_autoptr(QDict) reply = set(s, property, value);

    g_assert_cmpint(qdict_haskey(reply, "return"), ==, success);
    g_assert_cmpint(qdict_haskey(reply, "error"), !=, success);
}

static void expect_result(QTestState *s, const char *expected)
{
    g_autofree char *actual = get(s, "usb-test-result");

    g_assert_cmpstr(actual, ==, expected);
}

static void expect_state(QTestState *s, const char *expected)
{
    g_autofree char *actual = get(s, "usb-test-cached-state-readback");

    g_assert_cmpstr(actual, ==, expected);
}

static void expect_descriptor(QTestState *s, const char *expected)
{
    g_autofree char *actual = get(s, "usb-test-descriptor-result");

    g_assert_cmpstr(actual, ==, expected);
}

static void test_usb_matrix(void)
{
    static const struct {
        const char *state;
        const char *setup;
        const char *result;
    } cases[] = {
        { DEFAULT_STATE, "8000000000000200", "prepared:0100" },
        { DEFAULT_STATE, "8100000000000200", "prepared:0000" },
        { DEFAULT_STATE, "8200000000000200", "prepared:0000" },
        { "config=1,ep0=1,out1=1,in2=2", "8200000080000200", "prepared:0100" },
        { DEFAULT_STATE, "8200000001000200", "prepared:0100" },
        { "config=0,ep0=2,out1=1,in2=2", "8200000001000200", "prepared:0100" },
        { "config=1,ep0=2,out1=2,in2=2", "8200000001000200", "prepared:0000" },
        { DEFAULT_STATE, "8200000082000200", "prepared:0000" },
        { "config=1,ep0=2,out1=1,in2=1", "8200000082000200", "prepared:0100" },
        { DEFAULT_STATE, "8200000081000200", "none" },
        { DEFAULT_STATE, "8200000002000200", "none" },
        { DEFAULT_STATE, "8200000003000200", "none" },
        { DEFAULT_STATE, "8000000000000000", "prepared:" },
        { DEFAULT_STATE, "8000000000000100", "prepared:01" },
        { DEFAULT_STATE, "8100000000000100", "prepared:00" },
        { DEFAULT_STATE, "8000000000000300", "prepared:0100" },
    };
    QTestState *s = start();
    g_autoptr(QDict) listing = qtest_qmp(s,
        "{'execute':'qom-list','arguments':{'path':%s}}", L1);
    QList *entries = qdict_get_qlist(listing, "return");
    unsigned found = 0;

    for (const QListEntry *entry = qlist_first(entries); entry;
         entry = qlist_next(entry)) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(entry));
        const char *name = qdict_get_str(item, "name");

        if (g_str_has_prefix(name, "usb-test-")) {
            found++;
        }
    }
    g_assert_cmpuint(found, ==, 6);
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        expect_set(s, "usb-test-cached-state", cases[i].state, true);
        expect_state(s, cases[i].state);
        expect_set(s, "usb-test-setup", cases[i].setup, true);
        expect_result(s, cases[i].result);
    }
    qtest_quit(s);
}

static void test_usb_descriptor_matrix(void)
{
    static const struct {
        const char *setup;
        const char *result;
    } cases[] = {
        { "8006000100000000", "prepared:" },
        { "8006000100000100", "prepared:12" },
        { "8006000100001200", "prepared:" DEVICE_HEX },
        { "8006000100001300", "prepared:" DEVICE_HEX },
        { "8006000200000000", "prepared:" },
        { "8006000200000100", "prepared:09" },
        { "8006000200000900", "prepared:090220000101046000" },
        { "8006000200000a00", "prepared:09022000010104600009" },
        { "8006000200001200", "prepared:09022000010104600009040000020000ff05" },
        { "8006000200001300", "prepared:090220000101046000"
                              "09040000020000ff0507" },
        { "8006000200001900", "prepared:090220000101046000"
                              "09040000020000ff0507050102400000" },
        { "8006000200001a00", "prepared:090220000101046000"
                              "09040000020000ff050705010240000007" },
        { "8006000200002000", "prepared:" TREE_HEX },
        { "8006000200002100", "prepared:" TREE_HEX },
        { "8006000200000A00", "prepared:09022000010104600009" },
    };
    QTestState *s = start();

    expect_descriptor(s, "none");
    expect_set(s, "usb-test-cached-state", DEFAULT_STATE, true);
    expect_set(s, "usb-test-setup", "8000000000000200", true);
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        expect_set(s, "usb-test-descriptor-setup", cases[i].setup, true);
        expect_descriptor(s, cases[i].result);
        expect_state(s, DEFAULT_STATE);
        expect_result(s, "prepared:0100");
    }
    qtest_quit(s);
}

static void test_usb_descriptor_errors_reset(void)
{
    static const char *invalid[] = {
        "80060002000020", "800600020000200000", "80060002000020gg",
        "0006000200002000", "8106000200002000", "8005000200002000",
        "8006000300002000", "8006000900002000",
        "8006010100002000", "8006010200002000",
        "8006000201002000", "8006000200012000",
        "8006000309002000", "8006000300002000",
        "8006000309042000",
    };
    QTestState *s = start();

    expect_set(s, "usb-test-cached-state", DEFAULT_STATE, true);
    expect_set(s, "usb-test-setup", "8000000000000200", true);
    expect_set(s, "usb-test-descriptor-setup", "8006000200002000", true);
    for (unsigned i = 0; i < G_N_ELEMENTS(invalid); i++) {
        expect_set(s, "usb-test-descriptor-setup", invalid[i], false);
        expect_descriptor(s, "prepared:" TREE_HEX);
        expect_state(s, DEFAULT_STATE);
        expect_result(s, "prepared:0100");
    }
    qtest_system_reset(s);
    expect_descriptor(s, "none");
    expect_state(s, "unset");
    expect_result(s, "none");
    qtest_quit(s);
}

static void test_usb_errors_reset(void)
{
    static const char *bad_setup[] = {
        "80000000000002", "800000000000020000", "80000000000002gg",
        "8001000000000200", "8000000100000200", "8000000000010200",
        "8200000001010200", "0000000000000200",
    };
    static const char *bad_state[] = {
        "config=2,ep0=2,out1=1,in2=2", "config=1,ep0=0,out1=1,in2=2",
        "config=1,ep0=2,out1=1,in2=3", "config=1, ep0=2,out1=1,in2=2",
        "config=1,ep0=2,out1=1,in2=2,extra=0",
    };
    QTestState *s = start();

    expect_state(s, "unset");
    expect_result(s, "none");
    expect_set(s, "usb-test-setup", "8000000000000200", false);
    expect_set(s, "usb-test-cached-state", DEFAULT_STATE, true);
    expect_set(s, "usb-test-setup", "8000000000000200", true);
    for (unsigned i = 0; i < G_N_ELEMENTS(bad_setup); i++) {
        expect_set(s, "usb-test-setup", bad_setup[i], false);
        expect_result(s, "prepared:0100");
        expect_state(s, DEFAULT_STATE);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(bad_state); i++) {
        expect_set(s, "usb-test-cached-state", bad_state[i], false);
        expect_result(s, "prepared:0100");
        expect_state(s, DEFAULT_STATE);
    }
    qtest_system_reset(s);
    expect_state(s, "unset");
    expect_result(s, "none");
    expect_set(s, "usb-test-setup", "8000000000000200", false);
    qtest_quit(s);
}

static void test_usb_software_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn1-l1-usb-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = start();
    to = qtest_init("-M none -cpu R10000 -S -incoming defer "
                    "-device sgi-l1,id=l1c" UART);
    expect_set(from, "usb-test-cached-state", DEFAULT_STATE, true);
    expect_set(from, "usb-test-setup", "8000000000000200", true);
    expect_set(from, "usb-test-descriptor-setup", "8006000200002000", true);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    expect_state(to, "unset");
    expect_result(to, "none");
    expect_descriptor(to, "none");
    expect_set(to, "usb-test-setup", "8000000000000200", false);
    expect_set(to, "usb-test-descriptor-setup", "8006000100001200", true);
    expect_descriptor(to, "prepared:" DEVICE_HEX);
    qtest_quit(from);
    qtest_quit(to);
    g_assert_cmpint(rmdir(dir), ==, 0);
}



#define QUERY_FIXTURE_BASE 0x12000000ULL
#define QUERY_TOPOLOGY 0x33cc

static void query_uart(unsigned owner)
{
    l1_test_base = 0x11000000ULL + owner * 0x1000;
}

static QTestState *query_start_config(char **paths, const char *const *serials,
                                      uint32_t topology,
                                      uint64_t last_identity,
                                      const char *attachments,
                                      const char *extra)
{
    GString *args = g_string_new("-M none -cpu R10000 -S ");
    QTestState *s;

    for (unsigned i = 0; i < 4; i++) {
        g_string_append_printf(args,
            "-device '{\"driver\":\"sgi-l1\",\"id\":\"qc%u\","
            "\"rack\":1,\"bay\":%u,\"auto-power\":false,"
            "\"network-422\":false%s",
            i, i + 1, i >= 2 ? ",\"brick-type\":\"pci-expansion\"" : "");
        if (paths) {
            g_string_append_printf(args,
                ",\"board-record-eeprom\":[\"%s\"]", paths[i]);
        }
        if (serials && serials[i]) {
            g_autofree char *escaped = g_strescape(serials[i], NULL);

            g_string_append_printf(args, ",\"brick-serial\":\"%s\"", escaped);
        }
        g_string_append_printf(args,
            "}' -device '{\"driver\":\"sgi-l1-uart\","
            "\"id\":\"qu%u\",\"controller\":\"qc%u\"}' ", i, i);
    }
    g_string_append_printf(args,
        "-device '{\"driver\":\"sgi-l1-query-routing-fixture\","
        "\"id\":\"query\",\"owner0\":\"qc0\",\"owner1\":\"qc1\","
        "\"owner2\":\"qc2\",\"owner3\":\"qc3\",\"identity0\":101,"
        "\"identity1\":102,\"identity2\":103,\"identity3\":%" PRIu64 ","
        "\"topology\":%u,\"reachable\":%u%s}' %s", last_identity,
        topology, topology, attachments, extra);
    s = qtest_init(args->str);
    g_string_free(args, true);
    for (unsigned i = 0; i < 4; i++) {
        g_autofree char *path = g_strdup_printf("/machine/peripheral/qu%u", i);
        query_uart(i);
        qtest_sysbus_mmio_map(s, path, 0, BASE);
    }
    qtest_sysbus_mmio_map(s, "/machine/peripheral/query", 0,
                          QUERY_FIXTURE_BASE);
    query_uart(0);
    return s;
}

static QTestState *query_start(char **paths, uint32_t topology,
                               uint64_t last_identity, const char *extra)
{
    return query_start_config(paths, NULL, topology, last_identity, "", extra);
}

static QTestState *query_start_attached(char **paths, const char *extra)
{
    return query_start_config(paths, NULL, QUERY_TOPOLOGY, 104,
                              ",\"attached0\":2,\"attached1\":3,"
                              "\"attached2\":0,\"attached3\":1", extra);
}

static void query_send(QTestState *s, unsigned issuer, uint32_t address,
                        uint16_t command, uint8_t channel,
                        const uint8_t *args, unsigned args_len, unsigned count)
{
    uint8_t request[128] = { channel };

    query_uart(issuer);
    set_destination(request, address);
    request[5] = command >> 8;
    request[6] = command;
    request[7] = count;
    if (args_len) {
        memcpy(request + 8, args, args_len);
    }
    send_frame(s, request, 8 + args_len, false);
}

static uint32_t query_address(unsigned owner, unsigned task)
{
    return (1u << 18) | ((owner + 1) << 12) | task;
}

static void query_identity(QTestState *s, unsigned issuer, unsigned serving,
                            uint8_t channel)
{
    uint8_t reply[131];

    query_send(s, issuer, query_address(serving, 6), 3, channel, NULL, 0, 0);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_cmphex(reply[0], ==, 0x20 | channel);
    g_assert_cmphex(reply[5], ==, 2);
    g_assert_cmphex(reply[10], ==, 0x41 + serving);
    g_assert_cmphex(reply[15], ==, serving >= 2 ? 0x25 : '4');
}

static void query_empty_except(QTestState *s, unsigned issuer)
{
    for (unsigned i = 0; i < 4; i++) {
        if (i != issuer) {
            query_uart(i);
            g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
        }
    }
    query_uart(issuer);
}

static void query_local_command(QTestState *s, unsigned owner, const char *text)
{
    uint8_t args[128] = { 1 }, reply[131];

    pstrcpy((char *)args + 1, sizeof(args) - 1, text);
    query_send(s, owner, 0x0ffff003, 0, 16, args, strlen(text) + 2, 1);
    g_assert_cmpuint(receive(s, reply), >=, 6);
    g_assert_cmphex(reply[1], ==, 0);
}

static void check_query_records(bool attached)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-query-records-XXXXXX", &error);
    char *paths[4];
    uint8_t images[4][64] = { { 0 } };
    uint8_t args[20], reply[131];
    QTestState *s;

    g_assert_no_error(error);
    for (unsigned i = 0; i < 4; i++) {
        paths[i] = g_strdup_printf("%s/owner%u.bin", dir, i);
        images[i][0] = 1;
        images[i][1] = 2;
        images[i][7] = 0xfd;
        images[i][18] = 4;
        images[i][20] = i + 1;
        images[i][31] = -(4 + i + 1);
        g_assert_true(g_file_set_contents(paths[i], (char *)images[i], 64,
                                          &error));
        g_assert_no_error(error);
    }
    s = attached ? query_start_attached(paths, "") :
                   query_start(paths, QUERY_TOPOLOGY, 104, "");
    for (unsigned issuer = 0; issuer < 4; issuer++) {
        for (unsigned serving = 0; serving < 4; serving++) {
            if ((issuer < 2) == (serving < 2)) {
                continue;
            }
            uint32_t address = attached ? 0x4ffff006 :
                                          query_address(serving, 6);

            if (attached && serving != (issuer + 2) % 4) {
                continue;
            }
            if (attached) {
                query_send(s, issuer, address, 3, issuer * 7 + serving,
                           NULL, 0, 0);
                g_assert_cmpuint(receive(s, reply), ==, 16);
                g_assert_cmphex(reply[0], ==, 0x20 | (issuer * 7 + serving));
                g_assert_cmphex(reply[10], ==, 0x41 + serving);
                g_assert_cmphex(reply[15], ==, serving >= 2 ? 0x25 : '4');
            } else {
                query_identity(s, issuer, serving, issuer * 7 + serving);
            }
            query_empty_except(s, issuer);
            integer(args, 0);
            integer(args + 5, 3);
            integer(args + 10, 0);
            integer(args + 15, 16);
            query_send(s, issuer, address | (attached ? 0 : 0xfe0),
                       6, 23, args, sizeof(args), 4);
            g_assert_cmpuint(receive(s, reply), ==, 28);
            g_assert_cmphex(reply[0], ==, 0x37);
            g_assert_cmpmem(reply + 12, 16, images[serving] + 16, 16);
            query_empty_except(s, issuer);
            query_send(s, issuer, address, 7, 31,
                       args, 5, 1);
            g_assert_cmpuint(receive(s, reply), ==, 51);
            g_assert_cmphex(reply[0], ==, 0x3f);
            g_assert_cmphex(reply[5], ==, 9);
            g_assert_cmphex(reply[10], ==, 1);
            query_empty_except(s, issuer);
            if (attached) {
                query_send(s, issuer, address, 0xc, 11, NULL, 0, 0);
                g_assert_cmpuint(receive(s, reply), ==, 46);
                g_assert_cmphex(reply[0], ==, 0x2b);
                g_assert_cmphex(reply[5], ==, 8);
                for (unsigned i = 6; i < 46; i++) {
                    g_assert_cmphex(reply[i], ==, 0);
                }
                query_empty_except(s, issuer);
            }
        }
    }
    qtest_quit(s);
    query_uart(0);
    for (unsigned i = 0; i < 4; i++) {
        unlink(paths[i]);
        g_free(paths[i]);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_query_owners(void)
{
    check_query_records(false);
}

static void test_attached_records(void)
{
    check_query_records(true);
}

static void query_expect_serial(QTestState *s, unsigned issuer,
                                 uint8_t channel, const char *serial)
{
    uint8_t reply[131], expected[64] = { 0x20 | channel, 0, 0, 0, 0, 1, 1 };
    unsigned length = strlen(serial) + 8;

    memcpy(expected + 7, serial, strlen(serial) + 1);
    g_assert_cmpuint(receive(s, reply), ==, length);
    g_assert_cmpmem(reply, length, expected, length);
    query_empty_except(s, issuer);
}

static void query_serial(QTestState *s, unsigned issuer, unsigned serving,
                          uint8_t channel, const char *serial,
                          const uint8_t *args, unsigned args_len,
                          unsigned count)
{
    query_send(s, issuer, query_address(serving, 6), 4, channel,
               args, args_len, count);
    query_expect_serial(s, issuer, channel, serial);
}

static void test_query_serial(void)
{
    const char *serials[] = { "compute-A", "compute-B", "expansion-A~}",
                              "expansion-B" };
    const uint8_t extra[] = { 0, 0, 0, 0, 7 };
    QTestState *s = query_start_config(NULL, serials, QUERY_TOPOLOGY,
                                      104, "", "");

    for (unsigned issuer = 0; issuer < 4; issuer++) {
        for (unsigned owner = 0; owner < 2; owner++) {
            unsigned serving = issuer < 2 ? 2 + owner : owner;
            uint8_t channel = (issuer * 7 + owner) & 0x1f;

            query_serial(s, issuer, serving, channel, serials[serving],
                          NULL, 0, 0);
            query_serial(s, issuer, serving, channel ^ 0x1f, serials[serving],
                          extra, sizeof(extra), 1);
        }
    }
    qtest_quit(s);
    query_uart(0);
}

static void test_query_serial_refusals(void)
{
    const char *serials[] = { NULL, "", "expansion-A~}", "expansion-B" };
    const uint8_t malformed[] = { 0x82, 0x44 };
    const uint32_t denied[] = { 0x0007f006, 0x0ffc3006, 0x00049006,
                                 0x4ffff006, 0x3ffff006 };
    uint8_t reply[131];
    QTestState *s = query_start_config(NULL, serials, QUERY_TOPOLOGY,
                                      104, "", "");

    for (unsigned issuer = 2; issuer < 4; issuer++) {
        for (unsigned serving = 0; serving < 2; serving++) {
            uint8_t channel = issuer * 5 + serving;
            uint8_t absent[] = { 0x20 | channel, 0xff, 0xff, 0xff, 0x98, 0 };

            query_send(s, issuer, query_address(serving, 6), 4, channel,
                       NULL, 0, 0);
            g_assert_cmpuint(receive(s, reply), ==, sizeof(absent));
            g_assert_cmpmem(reply, sizeof(absent), absent, sizeof(absent));
            query_empty_except(s, issuer);
        }
    }
    query_send(s, 0, query_address(2, 6), 4, 7,
               malformed, sizeof(malformed), 1);
    {
        const uint8_t invalid[] = { 0x27, 0xff, 0xff, 0xff, 0x9c, 0 };

        g_assert_cmpuint(receive(s, reply), ==, sizeof(invalid));
        g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(denied); i++) {
        query_send(s, 0, denied[i], 4, 11, NULL, 0, 0);
        expect_router_error(s, 11);
        query_empty_except(s, 0);
    }
    query_send(s, 0, query_address(2, 6), 8, 13, NULL, 0, 0);
    expect_router_error(s, 13);
    query_send(s, 0, query_address(2, 3), 4, 13, NULL, 0, 0);
    expect_router_error(s, 13);
    qtest_writeq(s, QUERY_FIXTURE_BASE, QUERY_TOPOLOGY & ~(1 << 2));
    query_send(s, 0, query_address(2, 6), 4, 17, NULL, 0, 0);
    expect_router_error(s, 17);
    qtest_writeq(s, QUERY_FIXTURE_BASE, QUERY_TOPOLOGY);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 8, 1);
    query_send(s, 0, query_address(2, 6), 4, 21, NULL, 0, 0);
    expect_router_error(s, 21);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 8, 0);
    query_serial(s, 0, 2, 21, serials[2], NULL, 0, 0);
    query_local_command(s, 3, "brick slot 3");
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 3);
    query_send(s, 0, query_address(2, 6), 4, 5, NULL, 0, 0);
    expect_router_error(s, 5);
    query_local_command(s, 3, "brick slot 4");
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 3);
    query_local_command(s, 2, "brick rack 9");
    query_local_command(s, 2, "brick slot 8");
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 2);
    query_send(s, 0, query_address(2, 6), 4, 5, NULL, 0, 0);
    expect_router_error(s, 5);
    query_send(s, 0, (9u << 18) | (8u << 12) | 6, 4, 5, NULL, 0, 0);
    query_expect_serial(s, 0, 5, serials[2]);
    g_assert_cmpuint(qtest_readq(s, QUERY_FIXTURE_BASE + 48), ==, 103);
    qtest_quit(s);
    query_uart(0);
}

static void test_query_refusals_reset(void)
{
    QTestState *s = query_start(NULL, QUERY_TOPOLOGY, 104, "");
    const uint16_t commands[] = { 0x2001, 0x2005, 0x2006, 0x1002, 0x1003 };
    const unsigned tasks[] = { 3, 5, 14, 18 };
    const uint32_t addresses[] = { 0x0007f006, 0x0ffc3006, 0x00049006,
                                   0x4ffff006, 0x3ffff006 };
    uint8_t arg[5];

    qtest_qmp_set_event_callback(s, reject_expansion_lifecycle_event, NULL);
    integer(arg, 0x41);
    for (unsigned issuer = 0; issuer < 4; issuer += 2) {
        unsigned serving = issuer ? 0 : 2;
        for (unsigned i = 0; i < G_N_ELEMENTS(commands); i++) {
            query_send(s, issuer, query_address(serving, 6), commands[i], 17,
                       arg, sizeof(arg), 1);
            expect_router_error(s, 17);
        }
        for (unsigned i = 0; i < G_N_ELEMENTS(tasks); i++) {
            query_send(s, issuer, query_address(serving, tasks[i]), 3, 9,
                       arg, sizeof(arg), 1);
            expect_router_error(s, 9);
        }
        query_empty_except(s, issuer);
    }
    g_assert_cmpstr(status(s), ==, "prelaunch");
    for (unsigned i = 0; i < 4; i++) {
        g_autofree char *path = g_strdup_printf("/machine/peripheral/qc%u", i);
        g_autoptr(QDict) display = qtest_qmp(s,
            "{'execute':'qom-get','arguments':{'path':%s,"
            "'property':'display-line-2'}}", path);
        g_assert_cmpstr(qdict_get_str(display, "return"), ==, "L1 running");
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        query_send(s, 0, addresses[i], 3, 4, NULL, 0, 0);
        expect_router_error(s, 4);
    }
    query_send(s, 0, 0x0ffff004, 3, 2, NULL, 0, 0);
    g_assert_cmphex(qtest_readq(s, BASE + 0x28), ==, 0x60);
    query_identity(s, 0, 0, 0);
    qtest_writeq(s, QUERY_FIXTURE_BASE, QUERY_TOPOLOGY & ~(1 << 2));
    query_send(s, 0, query_address(2, 6), 3, 7, NULL, 0, 0);
    expect_router_error(s, 7);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 0);
    g_assert_cmphex(qtest_readq(s, QUERY_FIXTURE_BASE), ==,
                    QUERY_TOPOLOGY & ~(1 << 2));
    qtest_qmp_set_event_callback(s, NULL, NULL);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(s, QUERY_FIXTURE_BASE), ==, QUERY_TOPOLOGY);
    query_identity(s, 0, 2, 7);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 8, 1);
    query_send(s, 0, query_address(2, 6), 3, 13, NULL, 0, 0);
    expect_router_error(s, 13);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 8, 0);
    query_identity(s, 0, 2, 13);
    qtest_quit(s);
    query_uart(0);
}

static void test_query_coordinates(void)
{
    QTestState *s = query_start(NULL, QUERY_TOPOLOGY, 104, "");
    uint8_t reply[131];

    query_local_command(s, 2, "brick slot 8");
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 2);
    query_send(s, 0, query_address(2, 6), 3, 8, NULL, 0, 0);
    expect_router_error(s, 8);
    query_send(s, 0, (1 << 18) | (8 << 12) | 6, 3, 8, NULL, 0, 0);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_cmphex(reply[10], ==, 0x48);
    g_assert_cmphex(reply[15], ==, 0x25);
    g_assert_cmpuint(qtest_readq(s, QUERY_FIXTURE_BASE + 48), ==, 103);
    g_assert_cmphex(qtest_readq(s, QUERY_FIXTURE_BASE), ==, QUERY_TOPOLOGY);
    query_local_command(s, 3, "brick slot 8");
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 3);
    query_send(s, 0, (1 << 18) | (8 << 12) | 6, 3, 8, NULL, 0, 0);
    expect_router_error(s, 8);
    qtest_quit(s);
    query_uart(0);
}

static void test_query_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-query-migrate-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;
    uint8_t reply[131];

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = query_start(NULL, QUERY_TOPOLOGY, 104, "");
    to = query_start(NULL, QUERY_TOPOLOGY, 104, "-incoming defer");
    query_local_command(from, 2, "brick slot 8");
    qtest_writeq(from, QUERY_FIXTURE_BASE + 16, 2);
    qtest_writeq(from, QUERY_FIXTURE_BASE, QUERY_TOPOLOGY & ~(1 << 3));
    query_send(from, 0, (1 << 18) | (8 << 12) | 6, 3, 19, NULL, 0, 0);
    query_send(from, 1, query_address(3, 6), 3, 29, NULL, 0, 0);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    query_uart(0);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[0], ==, 0x33);
    g_assert_cmphex(reply[10], ==, 0x48);
    query_uart(1);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[0], ==, 0x3d);
    g_assert_cmphex(reply[10], ==, 0x44);
    g_assert_cmphex(qtest_readq(to, QUERY_FIXTURE_BASE), ==,
                    QUERY_TOPOLOGY & ~(1 << 3));
    query_send(to, 0, query_address(3, 6), 3, 3, NULL, 0, 0);
    expect_router_error(to, 3);
    query_send(to, 0, (1 << 18) | (8 << 12) | 6, 3, 3, NULL, 0, 0);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[10], ==, 0x48);
    qtest_quit(from);
    qtest_quit(to);
    query_uart(0);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_query_migration_mismatch(void)
{
    for (unsigned mismatch = 0; mismatch < 2; mismatch++) {
        GError *error = NULL;
        g_autofree char *dir = g_dir_make_tmp("l1-query-mismatch-XXXXXX",
                                            &error);
        g_autofree char *socket = NULL, *uri = NULL;
        QTestState *from, *to;

        g_assert_no_error(error);
        socket = g_build_filename(dir, "migration.sock", NULL);
        uri = g_strdup_printf("unix:%s", socket);
        from = query_start(NULL, QUERY_TOPOLOGY, 104, "");
        to = query_start(NULL, mismatch ? QUERY_TOPOLOGY & ~(1 << 3) :
                          QUERY_TOPOLOGY, mismatch ? 104 : 105,
                          "-incoming defer");
        qtest_set_expected_status(to, EXIT_FAILURE);
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        qtest_wait_qemu(to);
        qtest_quit(to);
        qtest_quit(from);
        unlink(socket);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
    query_uart(0);
}

static void test_attached_identity(void)
{
    QTestState *s = query_start_attached(NULL, "");
    uint8_t reply[131];

    for (unsigned issuer = 0; issuer < 4; issuer++) {
        unsigned serving = (issuer + 2) % 4;
        query_send(s, issuer, 0x4ffff006, 3, issuer * 7, NULL, 0, 0);
        g_assert_cmpuint(receive(s, reply), ==, 16);
        g_assert_cmphex(reply[0], ==, 0x20 | (issuer * 7));
        g_assert_cmphex(reply[10], ==, 0x41 + serving);
        g_assert_cmphex(reply[15], ==, serving >= 2 ? 0x25 : '4');
        query_empty_except(s, issuer);
    }
    qtest_quit(s);
    query_uart(0);
}


static void test_attached_refusals_reset(void)
{
    QTestState *s = query_start_attached(NULL, "");
    const uint16_t denied[] = { 0x2001, 0x2005, 0x2006, 0x1002, 0x1003, 1, 4 };
    const uint32_t addresses[] = { 0x4ffff206, 0x40043006, 0x4ffff003,
                                   0x4ffff005, 0x4ffff00e };
    const uint8_t malformed[] = { 0x82, 0x44 };
    const uint8_t short_format[] = { 1, 0 };
    const uint8_t invalid[] = { 0x37, 0xff, 0xff, 0xff, 0x9c, 0 };
    uint8_t reply[131];

    qtest_qmp_set_event_callback(s, reject_expansion_lifecycle_event, NULL);
    for (unsigned issuer = 0; issuer < 4; issuer++) {
        for (unsigned i = 0; i < G_N_ELEMENTS(denied); i++) {
            query_send(s, issuer, 0x4ffff006, denied[i], 17, NULL, 0, 0);
            expect_router_error(s, 17);
        }
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        query_send(s, 0, addresses[i], 3, 6, NULL, 0, 0);
        expect_router_error(s, 6);
    }
    query_send(s, 0, query_address(2, 6), 0xc, 6, NULL, 0, 0);
    expect_router_error(s, 6);
    query_send(s, 0, 0x4ffff006, 3, 23, malformed, sizeof(malformed), 1);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(invalid));
    g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    query_send(s, 0, 0x4ffff006, 6, 23, NULL, 0, 0);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(invalid));
    g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    query_send(s, 0, 0x4ffff006, 7, 23, short_format, sizeof(short_format), 1);
    g_assert_cmpuint(receive(s, reply), ==, sizeof(invalid));
    g_assert_cmpmem(reply, sizeof(invalid), invalid, sizeof(invalid));
    g_assert_cmpstr(status(s), ==, "prelaunch");
    query_empty_except(s, 0);
    qtest_writeq(s, QUERY_FIXTURE_BASE, QUERY_TOPOLOGY & ~(1 << 2));
    query_send(s, 0, 0x4ffff006, 3, 5, NULL, 0, 0);
    expect_router_error(s, 5);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 0);
    query_send(s, 0, 0x4ffff006, 3, 5, NULL, 0, 0);
    expect_router_error(s, 5);
    qtest_qmp_set_event_callback(s, NULL, NULL);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    query_send(s, 0, 0x4ffff006, 3, 5, NULL, 0, 0);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_cmphex(reply[10], ==, 0x43);
    g_assert_cmphex(reply[15], ==, 0x25);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 8, 1);
    query_send(s, 0, 0x4ffff006, 3, 9, NULL, 0, 0);
    expect_router_error(s, 9);
    qtest_writeq(s, QUERY_FIXTURE_BASE + 8, 0);
    qtest_quit(s);
    s = query_start(NULL, QUERY_TOPOLOGY, 104, "");
    query_send(s, 0, 0x4ffff006, 3, 8, NULL, 0, 0);
    expect_router_error(s, 8);
    query_identity(s, 0, 0, 8);
    qtest_quit(s);
    query_uart(0);
}

static void test_attached_coordinates(void)
{
    QTestState *s = query_start_attached(NULL, "");
    uint8_t reply[131];

    query_local_command(s, 2, "brick rack 9");
    query_local_command(s, 2, "brick slot 8");
    qtest_writeq(s, QUERY_FIXTURE_BASE + 16, 2);
    query_send(s, 0, 0x4ffff006, 3, 28, NULL, 0, 0);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_cmphex(reply[0], ==, 0x3c);
    g_assert_cmphex(reply[9], ==, 2);
    g_assert_cmphex(reply[10], ==, 0x48);
    g_assert_cmphex(reply[15], ==, 0x25);
    query_send(s, 0, query_address(2, 6), 3, 28, NULL, 0, 0);
    expect_router_error(s, 28);
    query_send(s, 0, (9 << 18) | (8 << 12) | 6, 3, 28, NULL, 0, 0);
    g_assert_cmpuint(receive(s, reply), ==, 16);
    g_assert_cmphex(reply[9], ==, 2);
    g_assert_cmphex(reply[10], ==, 0x48);
    g_assert_cmpuint(qtest_readq(s, QUERY_FIXTURE_BASE + 48), ==, 103);
    query_empty_except(s, 0);
    qtest_quit(s);
    query_uart(0);
}

static void test_attached_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-attached-migrate-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;
    uint8_t reply[131];

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = query_start_attached(NULL, "");
    to = query_start_attached(NULL, "-incoming defer");
    query_local_command(from, 2, "brick slot 8");
    qtest_writeq(from, QUERY_FIXTURE_BASE + 16, 2);
    qtest_writeq(from, QUERY_FIXTURE_BASE, QUERY_TOPOLOGY & ~(1 << 7));
    query_send(from, 0, 0x4ffff006, 3, 19, NULL, 0, 0);
    query_send(from, 1, 0x4ffff006, 3, 31, NULL, 0, 0);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");
    query_uart(0);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[0], ==, 0x33);
    g_assert_cmphex(reply[10], ==, 0x48);
    query_uart(1);
    expect_router_error(to, 31);
    g_assert_cmphex(qtest_readq(to, QUERY_FIXTURE_BASE), ==,
                    QUERY_TOPOLOGY & ~(1 << 7));
    query_send(to, 1, 0x4ffff006, 3, 12, NULL, 0, 0);
    expect_router_error(to, 12);
    query_send(to, 0, 0x4ffff006, 3, 12, NULL, 0, 0);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[10], ==, 0x48);
    query_empty_except(to, 0);
    qtest_qmp_assert_success(to, "{'execute':'system_reset'}");
    query_send(to, 1, 0x4ffff006, 3, 12, NULL, 0, 0);
    g_assert_cmpuint(receive(to, reply), ==, 16);
    g_assert_cmphex(reply[10], ==, 0x44);
    qtest_quit(from);
    qtest_quit(to);
    query_uart(0);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_attached_migration_mismatch(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-attached-mismatch-XXXXXX",
                                        &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = query_start_attached(NULL, "");
    to = query_start_config(NULL, NULL, QUERY_TOPOLOGY, 104,
        ",\"attached0\":3,\"attached1\":3,\"attached2\":0,\"attached3\":1",
        "-incoming defer");
    qtest_set_expected_status(to, EXIT_FAILURE);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    qtest_wait_qemu(to);
    qtest_quit(to);
    qtest_quit(from);
    query_uart(0);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_attached_composition_refusal(void)
{
    if (g_test_subprocess()) {
        g_autofree char *selection = g_strdup_printf(
            ",\"attached0\":%s", g_getenv("L1_BAD_ATTACHMENT"));
        QTestState *s = query_start_config(NULL, NULL, QUERY_TOPOLOGY, 104,
                                          selection, "");
        qtest_quit(s);
    } else {
        const char *owners[] = { "0", "1", "4" };
        for (unsigned i = 0; i < G_N_ELEMENTS(owners); i++) {
            g_setenv("L1_BAD_ATTACHMENT", owners[i], true);
            g_test_trap_subprocess(NULL, 0, 0);
            g_test_trap_assert_failed();
            g_test_trap_assert_stderr(i == 1 ? "*no registry association*" :
                                             "*Invalid L1 attached owner*");
        }
        g_unsetenv("L1_BAD_ATTACHMENT");
    }
}

#define BIC_STARTUP_BASE UINT64_C(0x12000000)

static QTestState *bic_start(unsigned population, unsigned failure,
                            bool selected, bool initial, const char *extra)
{
    QTestState *s = qtest_initf(
        "-M none -cpu R10000 -S -device sgi-l1-bic-startup-fixture,id=startup,"
        "population=%u,fail-mask=%u,selected=%s,initial-set=%s "
        "-device sgi-l1-uart,id=startup-uart,"
        "controller=/machine/peripheral/startup/l1 %s",
        population, failure, selected ? "on" : "off",
        initial ? "on" : "off", extra);

    qtest_sysbus_mmio_map(s, "/machine/peripheral/startup", 0,
                          BIC_STARTUP_BASE);
    l1_test_base = 0x11000000ULL;
    qtest_sysbus_mmio_map(s, "/machine/peripheral/startup-uart", 0, BASE);
    return s;
}

static uint64_t bic_read(QTestState *s, unsigned offset)
{
    return qtest_readq(s, BIC_STARTUP_BASE + offset);
}

static void bic_write(QTestState *s, unsigned offset, uint64_t value)
{
    qtest_writeq(s, BIC_STARTUP_BASE + offset, value);
}

static void bic_operations(QTestState *s, unsigned population,
                           uint16_t coordinates)
{
    g_assert_cmpuint(bic_read(s, 0), ==, 2 * population);
    for (unsigned i = 0; i < population; i++) {
        uint64_t destination = ((uint64_t)i << 32) | ((0x8c + 2 * i) << 16);

        g_assert_cmphex(bic_read(s, 16 + 16 * i), ==,
                        destination | 0x1300 | (coordinates >> 8));
        g_assert_cmphex(bic_read(s, 24 + 16 * i), ==,
                        destination | 0x1200 | (coordinates & 0xff));
    }
}

static void test_bic_startup_operations(void)
{
    for (unsigned population = 1; population <= 2; population++) {
        for (unsigned failure = 0; failure < (1u << (2 * population));
             failure++) {
            QTestState *s = bic_start(population, failure, true, true, "");

            bic_operations(s, population, 0x41);
            for (unsigned i = 0; i < population; i++) {
                uint16_t expected = (failure & (1u << (2 * i)) ? 0xab00 : 0) |
                    (failure & (2u << (2 * i)) ? 0xcd : 0x41);

                g_assert_cmphex(bic_read(s, 88 + 8 * i), ==, expected);
            }
            /* The binding cannot change after realization. */
            bic_write(s, 104, 0);
            qtest_quit(s);
        }
    }
    for (unsigned failure = 1; failure <= 2; failure++) {
        QTestState *s = bic_start(1, failure, true, false, "");

        bic_operations(s, 1, 0x41);
        g_assert_cmphex(bic_read(s, 88), ==, UINT64_C(1) << 63);
        bic_write(s, 8, 0);
        bic_write(s, 80, 0);
        g_assert_cmphex(bic_read(s, 88), ==, 0x41);
        qtest_quit(s);
    }
}

static void test_bic_startup_failure_visibility(void)
{
    GError *error = NULL;
    g_autofree char *path = NULL, *log = NULL;
    g_autofree char *quoted = NULL, *extra = NULL;
    QTestState *s;
    int fd = g_file_open_tmp("l1-bic-operation-XXXXXX.txt", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    quoted = g_shell_quote(path);
    extra = g_strdup_printf("-trace enable=sgi_l1_bic_startup_operation "
                            "-d guest_errors -D %s", quoted);
    s = bic_start(1, 3, true, true, extra);
    bic_operations(s, 1, 0x41);
    g_assert_cmphex(bic_read(s, 88), ==, 0xabcd);
    bic_write(s, 8, 0);
    bic_write(s, 80, 0);
    g_assert_cmphex(bic_read(s, 88), ==, 0x41);
    qtest_quit(s);
    g_assert_true(g_file_get_contents(path, &log, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(log, "sgi-l1: BIC startup operation failed: "
                           "position=0 bus=0 address=0x8c "
                           "command=0x13 value=0x00"));
    g_assert_nonnull(strstr(log, "sgi-l1: BIC startup operation failed: "
                           "position=0 bus=0 address=0x8c "
                           "command=0x12 value=0x41"));
    g_assert_nonnull(strstr(log, "command=0x13 value=0x00 completed=0"));
    g_assert_nonnull(strstr(log, "command=0x12 value=0x41 completed=0"));
    g_assert_nonnull(strstr(log, "command=0x13 value=0x00 completed=1"));
    g_assert_nonnull(strstr(log, "command=0x12 value=0x41 completed=1"));
    g_assert_cmpint(unlink(path), ==, 0);
}

static void test_bic_startup_resets(void)
{
    QTestState *s = bic_start(1, 0, true, true, "");
    uint8_t reply[131];

    bic_write(s, 64, 9);
    bic_write(s, 72, 5);
    bic_operations(s, 1, 0x41);
    g_assert_cmphex(bic_read(s, 88), ==, 0x41);
    /* The existing reboot request activates settings without resetting BIC. */
    bic_write(s, 0, 0);
    g_assert_cmpuint(general(s, 0x4002, NULL, 0, 0, reply), ==, 6);
    bic_operations(s, 1, 0x245);
    g_assert_cmphex(bic_read(s, 88), ==, 0x245);
    bic_write(s, 8, 1);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    qtest_qmp_eventwait(s, "RESET");
    bic_operations(s, 1, 0x245);
    /* Reset-enter restored the high byte before the failed startup high. */
    g_assert_cmphex(bic_read(s, 88), ==, 0xab45);
    bic_write(s, 80, 1);
    g_assert_cmpuint(bic_read(s, 0), ==, 0);
    g_assert_cmphex(bic_read(s, 88), ==, 0xabcd);
    bic_write(s, 8, 0);
    bic_write(s, 80, 0);
    bic_operations(s, 1, 0x245);
    g_assert_cmphex(bic_read(s, 88), ==, 0x245);
    qtest_quit(s);

    s = bic_start(1, 0, false, true, "");
    g_assert_cmpuint(bic_read(s, 0), ==, 0);
    g_assert_cmphex(bic_read(s, 88), ==, 0xabcd);
    bic_write(s, 64, 9);
    bic_write(s, 80, 0);
    qtest_qmp_assert_success(s, "{'execute':'system_reset'}");
    qtest_qmp_eventwait(s, "RESET");
    g_assert_cmpuint(bic_read(s, 0), ==, 0);
    g_assert_cmphex(bic_read(s, 88), ==, 0xabcd);
    qtest_quit(s);
}

static void test_bic_startup_migration(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-bic-migration-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = bic_start(1, 1, true, true, "");
    to = bic_start(1, 0, true, true, "-incoming defer");
    bic_write(from, 64, 9);
    bic_write(from, 72, 5);
    bic_write(to, 0, 0);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    /* Destination completion state came from the stream, with no replay. */
    g_assert_cmpuint(bic_read(to, 0), ==, 0);
    g_assert_cmphex(bic_read(to, 88), ==, 0xab41);
    bic_write(to, 8, 0);
    bic_write(to, 80, 0);
    bic_operations(to, 1, 0x245);
    g_assert_cmphex(bic_read(to, 88), ==, 0x245);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

static void test_bic_startup_migration_mismatch(void)
{
    for (unsigned mismatch = 0; mismatch < 3; mismatch++) {
        GError *error = NULL;
        g_autofree char *dir = g_dir_make_tmp("l1-bic-mismatch-XXXXXX", &error);
        g_autofree char *socket = NULL, *uri = NULL;
        QTestState *from, *to;

        g_assert_no_error(error);
        socket = g_build_filename(dir, "migration.sock", NULL);
        uri = g_strdup_printf("unix:%s", socket);
        from = bic_start(1, 0, true, true, "");
        to = bic_start(mismatch == 1 ? 2 : 1, 0, mismatch != 0, true,
            mismatch == 2 ? "-global "
                            "sgi-l1-bic-startup-fixture.identity-base=10 "
                            "-incoming defer" : "-incoming defer");
        qtest_set_expected_status(to, EXIT_FAILURE);
        qtest_qmp_assert_success(to,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        qtest_qmp_assert_success(from,
            "{'execute':'migrate','arguments':{'uri':%s}}", uri);
        qtest_wait_qemu(to);
        qtest_quit(to);
        qtest_quit(from);
        unlink(socket);
        g_assert_cmpint(rmdir(dir), ==, 0);
    }
}

static void test_bic_startup_active_save(void)
{
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp("l1-bic-active-XXXXXX", &error);
    g_autofree char *socket = NULL, *uri = NULL;
    QTestState *from, *to;
    SgiWait w;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = bic_start(1, 0, true, true, "");
    to = bic_start(1, 0, true, true, "-incoming defer");
    bic_write(from, 112, 1);
    qtest_set_expected_status(to, EXIT_FAILURE);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_start(&w, "refused migration to fail");
    for (;;) {
        g_autoptr(QDict) status = qtest_qmp_assert_success_ref(from,
            "{'execute':'query-migrate'}");

        if (g_str_equal(qdict_get_str(status, "status"), "failed")) {
            break;
        }
        sgi_wait_pause(&w, 1000);
    }
    bic_write(from, 112, 0);
    qtest_wait_qemu(to);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A standalone controller's own address, with the task in the low bits. */
#define VBRICK_ADDRESS 0x0ffff000u

static void vbrick_request(QTestState *s, uint32_t address, uint16_t command,
                            uint8_t channel, bool malformed)
{
    uint8_t request[] = { channel, address >> 24, address >> 16,
                          address >> 8, address, command >> 8, command,
                          malformed ? 1 : 0 };

    send_frame(s, request, sizeof(request), false);
}

static void vbrick_expect(QTestState *s, uint8_t channel, int status)
{
    uint8_t reply[131];
    uint8_t expected[] = { 0x20 | channel, status >> 24, status >> 16,
                           status >> 8, status, 0 };

    g_assert_cmpuint(receive(s, reply), ==, sizeof(expected));
    g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
}

/*
 * The V-brick discovery-reference profile refuses what no capture gives:
 * identity, EEPROM, environment and lifecycle queries on the system task
 * answer -104, a malformed request -100, and other tasks and text commands
 * -101.
 */
static void vbrick_query_check(QTestState *s)
{
    static const uint16_t commands[] = {
        3, 4, 6, 7, 0xc, 1, 0x1002, 0x1003, 0x2001, 0xffff,
    };
    static const char *text_commands[] = {
        "pwr d", "reset", "env", "eeprom",
    };

    for (unsigned i = 0; i < ARRAY_SIZE(commands); i++) {
        vbrick_request(s, VBRICK_ADDRESS | 6, commands[i], i, false);
        vbrick_expect(s, i, -104);
    }
    vbrick_request(s, VBRICK_ADDRESS | 6, 3, 19, true);
    vbrick_expect(s, 19, -100);
    for (unsigned task = 3; task <= 21; task++) {
        if (task == 6) {
            continue;
        }
        vbrick_request(s, VBRICK_ADDRESS | task, 0x1002, 20, false);
        vbrick_expect(s, 20, -101);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(text_commands); i++) {
        uint8_t request[64] = { 23 };
        size_t n = strlen(text_commands[i]) + 1;

        set_destination(request, VBRICK_ADDRESS | 3);
        request[7] = 1;
        request[8] = 1;
        memcpy(request + 9, text_commands[i], n);
        send_frame(s, request, 9 + n, false);
        vbrick_expect(s, 23, -101);
    }
}

/*
 * The profile on a standalone controller, as no topology fits a V-brick:
 * it refuses without raising a node reset, and a system reset leaves the
 * refusals in place.
 */
static void test_vbrick_reference_refusals(void)
{
    QTestState *s = start_irouter("brick-type=vbrick-discovery-reference",
                                  false, "");

    qtest_irq_intercept_out_named(s, "/machine/peripheral/l1c", "node-reset");
    vbrick_query_check(s);
    g_assert_cmpuint(qtest_get_irq_raise_count(s, 0), ==, 0);
    qtest_system_reset(s);
    qtest_sysbus_mmio_map(s, PATH, 0, BASE);
    vbrick_query_check(s);
    qtest_quit(s);
}

static void test_vbrick_compat_refusal(void)
{
    QTestState *s = start_irouter("brick-type=vbrick-discovery-reference,"
        "brick-type-code=0x34,o300-l1cmd-compat=on,irouter-compat=on",
        false, "");
    uint8_t request[128];
    size_t length = irouter_brick_request(request);

    send_frame(s, request, length, false);
    expect_router_error(s, 16);
    vbrick_request(s, 0x0ffff006, 3, 17, false);
    vbrick_expect(s, 17, -104);
    qtest_quit(s);
}

static void test_vbrick_profile_mismatch(void)
{
    g_autofree char *dir = g_dir_make_tmp("vbrick-l1-mismatch-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    QTestState *from = qtest_init("-M none -cpu R10000 -S "
        "-device sgi-l1,id=l1c,brick-type=vbrick-discovery-reference" UART);
    QTestState *to = qtest_init("-M none -cpu R10000 -S -incoming defer "
                               "-device sgi-l1,id=l1c" UART);

    qtest_set_expected_status(to, EXIT_FAILURE);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    qtest_wait_qemu(to);
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(uri + 5);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn1/l1/vbrick/reference-refusals",
                   test_vbrick_reference_refusals);
    qtest_add_func("sn1/l1/vbrick/profile-mismatch",
                   test_vbrick_profile_mismatch);
    qtest_add_func("sn1/l1/vbrick/compat-refusal",
                   test_vbrick_compat_refusal);
    qtest_add_func("sn1/l1/bic-startup/failure-visibility",
                   test_bic_startup_failure_visibility);
    qtest_add_func("sn1/l1/bic-startup/active-save",
                   test_bic_startup_active_save);
    qtest_add_func("sn1/l1/bic-startup/operations",
                   test_bic_startup_operations);
    qtest_add_func("sn1/l1/bic-startup/resets", test_bic_startup_resets);
    qtest_add_func("sn1/l1/bic-startup/migration", test_bic_startup_migration);
    qtest_add_func("sn1/l1/bic-startup/migration-mismatch",
                   test_bic_startup_migration_mismatch);
    qtest_add_func("sn1/l1/uart", test_uart);
    qtest_add_func("sn1/l1/frames", test_frames);
    qtest_add_func("sn1/l1/output-escape-startup",
                   test_output_escape_startup);
    qtest_add_func("sn1/l1/identity", test_identity);
    qtest_add_func("sn1/l1/errors", test_errors);
    qtest_add_func("sn1/l1/irouter/brick-exact", test_irouter_brick_exact);
    qtest_add_func("sn1/l1/irouter/fragment-channel-transport",
                   test_irouter_fragment_channel_transport);
    qtest_add_func("sn1/l1/irouter/reset-negative",
                   test_irouter_reset_and_negative);
    qtest_add_func("sn1/l1/irouter/replacement-pending",
                   test_irouter_replace_pending);
    qtest_add_func("sn1/l1/irouter/multifragment-refusal",
                   test_irouter_multifragment_refusal);
    qtest_add_func("sn1/l1/irouter/nonzero-destination-routing",
                   test_irouter_nonzero_destination_routing);
    qtest_add_func("sn1/l1/irouter/identity-overrides",
                   test_irouter_identity_overrides);
    qtest_add_func("sn1/l1/irouter/partial-migration",
                   test_irouter_partial_migration);
    qtest_add_func("sn1/l1/irouter/plain-command",
                   test_irouter_plain_command);
    qtest_add_func("sn1/l1/irouter/sequence-preservation",
                   test_irouter_sequence_preservation);
    qtest_add_func("sn1/l1/o300-irouter/brick", test_o300_irouter_brick);
    qtest_add_func("sn1/l1/o300-irouter/version", test_o300_irouter_version);
    qtest_add_func("sn1/l1/o300-irouter/serial-all",
                   test_o300_irouter_serial_all);
    qtest_add_func("sn1/l1/o300-irouter/overrides",
                   test_o300_irouter_overrides);
    qtest_add_func("sn1/l1/o300-irouter/selection",
                   test_o300_irouter_selection);
    qtest_add_func("sn1/l1/o300-irouter/isolation-reset",
                   test_o300_irouter_isolation_reset);
    qtest_add_func("sn1/l1/o300-irouter/ordinary-requests",
                   test_o300_irouter_ordinary_requests);
    qtest_add_func("sn1/l1/o300-irouter/partial-migration",
                   test_o300_irouter_partial_migration);
    qtest_add_func("sn1/l1/o300-irouter/raw-board-record",
                   test_o300_irouter_raw_board_record);
    qtest_add_func("sn1/l1/reset", test_reset);
    qtest_add_func("sn1/l1/eeprom", test_eeprom);
    qtest_add_func("sn1/l1/eeprom-six-entries", test_eeprom_six_entries);
    qtest_add_func("sn1/l1/attached-routing/records", test_attached_records);
    qtest_add_func("sn1/l1/attached-routing/refusals-reset",
                   test_attached_refusals_reset);
    qtest_add_func("sn1/l1/attached-routing/coordinates",
                   test_attached_coordinates);
    qtest_add_func("sn1/l1/attached-routing/migration",
                   test_attached_migration);
    qtest_add_func("sn1/l1/attached-routing/migration-mismatch",
                   test_attached_migration_mismatch);
    qtest_add_func("sn1/l1/attached-routing/composition-refusal",
                   test_attached_composition_refusal);
    qtest_add_func("sn1/l1/attached-routing/identity", test_attached_identity);
    qtest_add_func("sn1/l1/query-routing/serial-refusals",
                   test_query_serial_refusals);
    qtest_add_func("sn1/l1/query-routing/serial", test_query_serial);
    qtest_add_func("sn1/l1/query-routing/owners", test_query_owners);
    qtest_add_func("sn1/l1/query-routing/refusals-reset",
                   test_query_refusals_reset);
    qtest_add_func("sn1/l1/query-routing/coordinates", test_query_coordinates);
    qtest_add_func("sn1/l1/query-routing/migration", test_query_migration);
    qtest_add_func("sn1/l1/query-routing/migration-mismatch",
                   test_query_migration_mismatch);
    qtest_add_func("sn1/l1/router/reboot-isolation",
                   test_router_reboot_isolation);
    qtest_add_func("sn1/l1/router/lifecycle-refusal",
                   test_router_lifecycle_refusal);
    qtest_add_func("sn1/l1/expansion/lifecycle-refusal",
                   test_expansion_lifecycle_refusal);
    qtest_add_func("sn1/l1/expansion/records", test_expansion_records);
    qtest_add_data_func("sn1/l1/profile-migration/ip34",
                        GUINT_TO_POINTER(0), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/unknown",
                        GUINT_TO_POINTER(1), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/ip45",
                        GUINT_TO_POINTER(2), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/ip35",
                        GUINT_TO_POINTER(3), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/ip37",
                        GUINT_TO_POINTER(4), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/pci-expansion",
                        GUINT_TO_POINTER(5), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/router",
                        GUINT_TO_POINTER(6), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/ip45-to-unknown",
                        GUINT_TO_POINTER(7), test_profile_migration);
    qtest_add_data_func("sn1/l1/profile-migration/unknown-to-ip45",
                        GUINT_TO_POINTER(8), test_profile_migration);
    qtest_add_func("sn1/l1/port-speed/migration",
                   test_port_speed_migration);
    qtest_add_func("sn1/l1/port-speed", test_port_speed);
    qtest_add_func("sn1/l1/port-speed/machine-profiles",
                   test_machine_port_speed_profiles);
    qtest_add_func("sn1/l1/node-board/machine-profiles",
                   test_machine_node_board_profiles);
    qtest_add_func("sn1/l1/onyx4-g2-type-request",
                   test_onyx4_g2_type_request);
    qtest_add_func("sn1/l1/node-board/cpu-context-global-overrides",
                   test_machine_cpu_context_global_overrides);
    qtest_add_func("sn1/l1/node-board/cpu-context-migration",
                   test_ip53_cpu_context_migration);
    qtest_add_func("sn1/l1/node-board/revision-migration",
                   test_machine_l1_revision_migration);
    qtest_add_func("sn1/l1/expansion/migration", test_expansion_migration);
    qtest_add_func("sn1/l1/expansion/input-refusal",
                   test_expansion_input_refusal);
    qtest_add_func("sn1/l1/expansion/oversize-refusal",
                   test_expansion_oversize_refusal);
    qtest_add_func("sn1/l1/expansion/migration-mismatch",
                   test_expansion_migration_mismatch);
    qtest_add_func("sn1/l1/eeprom-selected-board", test_selected_board);
    qtest_add_func("sn1/l1/eeprom-selected-spd", test_selected_spd);
    qtest_add_func("sn1/l1/eeprom-selected-raw-conflict",
                   test_selected_raw_conflict);
    qtest_add_func("sn1/l1/board-area-validity", test_board_area_validity);
    qtest_add_func("sn1/l1/migration", test_migration);
    qtest_add_func("sn1/l1/eeprom-migration", test_eeprom_migration);
    qtest_add_func("sn1/l1/eeprom-selected-migration",
                   test_selected_migration);
    qtest_add_func("sn1/l1/console", test_console);
    qtest_add_func("sn1/l1/poweroff", test_poweroff);
    qtest_add_func("sn1/l1/fresh-off", test_fresh_off);
    qtest_add_data_func("sn1/l1/env/workstation-ip59", &env_ws_ip59,
                        test_env);
    qtest_add_data_func("sn1/l1/env/workstation-ip53", &env_ws_ip53,
                        test_env);
    qtest_add_data_func("sn1/l1/env/2u-ip59", &env_2u_ip59, test_env);
    qtest_add_data_func("sn1/l1/env/2u-ip53", &env_2u_ip53, test_env);
    qtest_add_data_func("sn1/l1/env/rack-workstation-ip59", &env_q_ip59,
                        test_env);
    qtest_add_data_func("sn1/l1/env/rack-workstation-ip53", &env_q_ip53,
                        test_env);
    qtest_add_data_func("sn1/l1/env/unpowered/workstation-ip59",
                        &env_ws_ip59, test_env_unpowered);
    qtest_add_data_func("sn1/l1/env/unpowered/2u-ip59", &env_2u_ip59,
                        test_env_unpowered);
    qtest_add_data_func("sn1/l1/env/unpowered/rack-workstation-ip59",
                        &env_q_ip59, test_env_unpowered);
    qtest_add_func("sn1/l1/env/unmodelled", test_env_unmodelled);
    qtest_add_func("sn1/l1/chimera/brick", test_chimera_brick);
    qtest_add_func("sn1/l1/o300/console-brick", test_o300_console_brick);
    qtest_add_func("sn1/l1/o300/console-brick-partition",
                   test_o300_console_brick_partition);
    qtest_add_func("sn1/l1/chimera/config", test_chimera_config);
    qtest_add_func("sn1/l1/chimera/serial-all", test_chimera_serial_all);
    qtest_add_func("sn1/l1/env/on-off", test_env_on_off);
    qtest_add_func("sn1/l1/env/disabled-rows", test_env_disabled_rows);
    qtest_add_func("sn1/l1/env/limits", test_env_limits);
    qtest_add_func("sn1/l1/env/on-clears", test_env_on_clears);
    qtest_add_func("sn1/l1/env/node-reset-keeps", test_env_node_reset_keeps);
    qtest_add_func("sn1/l1/env/fan-speed-ranges", test_fan_speed_ranges);
    qtest_add_func("sn1/l1/env/power-off-rows", test_env_power_off_rows);
    qtest_add_func("sn1/l1/env/custom-limits", test_env_custom_limits);
    qtest_add_func("sn1/l1/chimera/power", test_chimera_power);
    qtest_add_func("sn1/l1/chimera/vcpu-differs", test_chimera_vcpu_differs);
    qtest_add_func("sn1/l1/chimera/brick-partition",
                   test_chimera_brick_partition);
    qtest_add_func("sn1/l1/env/altitude-powered", test_env_altitude_powered);
    qtest_add_func("sn1/l1/chimera/serial-unset", test_chimera_serial_unset);
    qtest_add_func("sn1/l1/env/fan-commands", test_fan_commands);
    qtest_add_func("sn1/l1/chimera/serial", test_chimera_serial);
    qtest_add_func("sn1/l1/env/restart-resets", test_env_restart_resets);
    qtest_add_func("sn1/l1/env/q-captured-rows", test_env_q_captured_rows);
    qtest_add_func("sn1/l1/env/monitor-only", test_env_monitor_only);
    qtest_add_func("sn1/l1/env/acknowledgements", test_env_acknowledgements);
    qtest_add_func("sn1/l1/env/migration", test_env_migration);
    qtest_add_func("sn1/l1/power", test_power);
    qtest_add_func("sn1/l1/node-reset", test_node_reset);
    qtest_add_func("sn1/l1/signals", test_signals);
    qtest_add_func("sn1/l1/signals-off", test_signals_off);
    qtest_add_func("sn1/l1/node-power-line", test_node_power_line);
    qtest_add_func("sn1/l1/reboot-l1", test_reboot_l1);
    qtest_add_func("sn1/l1/selection", test_selection);
    qtest_add_func("sn1/l1/lifecycle-persistence", test_lifecycle_persistence);
    qtest_add_func("sn1/l1/lifecycle-migration", test_lifecycle_migration);
    qtest_add_func("sn1/l1/route-forms", test_route_forms);
    qtest_add_func("sn1/l1/peer-pair", test_peer_pair);
    qtest_add_func("sn1/l1/peer-power", test_peer_power);
    qtest_add_func("sn1/l1/peer-power-notice", test_peer_power_notice);
    qtest_add_func("sn1/l1/peer-nested-ctc", test_peer_nested_ctc);
    qtest_add_func("sn1/l1/io-peer-slot", test_io_peer_slot);
    qtest_add_func("sn1/l1/command-interpreter", test_command_interpreter);
    qtest_add_func("sn1/l1/receive-tolerance", test_receive_tolerance);
    qtest_add_func("sn1/l1/request-log", test_request_log);
    qtest_add_func("sn1/l1/console-retarget", test_console_retarget);
    qtest_add_func("sn1/l1/console-short-frames", test_console_short_frames);
    qtest_add_func("sn1/l1/general-reads", test_general_reads);
    qtest_add_func("sn1/l1/missing-revision", test_missing_revision);
    qtest_add_func("sn1/l1/ip34-identity-needs-supplied-type",
                   test_ip34_identity_needs_supplied_type);
    qtest_add_func("sn1/l1/fuel-mac-eeprom", test_fuel_mac_eeprom);
    qtest_add_func("sn1/l1/identity-defaults", test_identity_defaults);
    qtest_add_func("sn1/l1/identity-index-names-the-node",
                   test_identity_index_names_the_node);
    qtest_add_func("sn1/l1/identity-index-bound", test_identity_index_bound);
    qtest_add_func("sn1/l1/identity-raw-override",
                   test_identity_raw_override);
    qtest_add_func("sn1/l1/identity-mac-text", test_identity_mac_text);
    qtest_add_func("sn1/l1/identity-system-board",
                   test_identity_system_board);
    qtest_add_func("sn1/l1/identity-system-board-overrides",
                   test_identity_system_board_overrides);
    qtest_add_func("sn1/l1/identity-system-board-serial-property",
                   test_identity_system_board_serial_property);
    qtest_add_func("sn1/l1/identity-rejects", test_identity_rejects);
    qtest_add_func("sn1/l1/brick-serial", test_brick_serial);
    qtest_add_func("sn1/l1/general-actions", test_general_actions);
    qtest_add_func("sn1/l1/power-cycle", test_power_cycle);
    qtest_add_func("sn1/l1/power-requests-off", test_power_requests_off);
    qtest_add_func("sn1/l1/reboot-request", test_reboot_request);
    qtest_add_func("sn1/l1/power-down-event", test_power_down_event);
    qtest_add_func("sn1/l1/power-down-no-event", test_power_down_no_event);
    qtest_add_func("sn1/l1/uart-interrupts", test_uart_interrupts);
    qtest_add_func("sn1/l1/uart-irq-migration", test_uart_irq_migration);
    qtest_add_func("sn1/l1/node-position", test_node_position);
    qtest_add_func("sn1/l1/node-position-migration",
                   test_node_position_migration);
    qtest_add_func("sn1/l1/node-position-range", test_node_position_range);
    qtest_add_func("sn1/l1/uart-unlinked", test_uart_unlinked);
    qtest_add_func("sn1/l1/uart-shared", test_uart_shared);
    qtest_add_func("sn1/l1/usb-software/matrix", test_usb_matrix);
    qtest_add_func("sn1/l1/usb-software/descriptor-matrix",
                   test_usb_descriptor_matrix);
    qtest_add_func("sn1/l1/usb-software/descriptor-errors-reset",
                   test_usb_descriptor_errors_reset);
    qtest_add_func("sn1/l1/usb-software/errors-reset",
                   test_usb_errors_reset);
    qtest_add_func("sn1/l1/usb-software/migration",
                   test_usb_software_migration);
    return g_test_run();
}
