/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's serial keyboard and mouse through the first Z85C30, with host
 * input injected over QMP (protocol: hardware/kbd-mouse.rst).
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define HPC1       UINT64_C(0x1fb80000)
#define INT2_STATUS (HPC1 + 0x1c3)
#define SERIAL_BIT 0x20
#define KEYBOARD   1
#define MOUSE      0
#define KBD_PATH   "/chardevs/sgi-indigo-kbd"
#define LINE_NS    (11 * 1000 * 1000)
#define REPEAT_MS  650

static char *tmpdir;

/* The boards' PROM sizes, which each refuses to start without. */
static size_t prom_size(const char *machine)
{
    return strstr(machine, "R3000A") ? 262144 : 524288;
}

static uint64_t ctrl(int channel)
{
    return HPC1 + 0xd00 + 3 + 8 * channel;
}

static uint64_t data(int channel)
{
    return ctrl(channel) + 4;
}

static QTestState *start(const char *machine)
{
    static const uint32_t spin[] = { 0x1000ffff, 0x00000000 };
    g_autofree uint8_t *image = g_malloc0(prom_size(machine));
    g_autofree char *path = g_build_filename(tmpdir, "spin.bin", NULL);
    g_autofree char *args = NULL;
    QTestState *qts;

    for (size_t i = 0; i < ARRAY_SIZE(spin); i++) {
        stl_be_p(image + 4 * i, spin[i]);
    }
    g_assert_true(g_file_set_contents(path, (char *)image, prom_size(machine),
                                      NULL));
    args = g_strdup_printf("-M %s -bios %s", machine, path);
    qts = qtest_init(args);
    for (int channel = 0; channel < 2; channel++) {
        /* 8-bit receiver and transmitter on, as the PROM sets them. */
        qtest_writeb(qts, ctrl(channel), 3);
        qtest_writeb(qts, ctrl(channel), 0xc1);
        qtest_writeb(qts, ctrl(channel), 5);
        qtest_writeb(qts, ctrl(channel), 0x68);
    }
    return qts;
}

/* Every byte the channel has, reading on while the device refills it. */
static GByteArray *drain(QTestState *qts, int channel)
{
    GByteArray *bytes = g_byte_array_new();

    while (qtest_readb(qts, ctrl(channel)) & 1) {
        uint8_t byte = qtest_readb(qts, data(channel));

        g_byte_array_append(bytes, &byte, 1);
    }
    return bytes;
}

static void expect(QTestState *qts, int channel, const char *what,
                   const uint8_t *want, size_t len)
{
    g_autoptr(GByteArray) got = drain(qts, channel);

    g_test_message("%s", what);
    g_assert_cmpmem(got->data, got->len, want, len);
}

static void expect_none(QTestState *qts, int channel)
{
    expect(qts, channel, "nothing", NULL, 0);
}

#define EXPECT(qts, ch, ...) \
    do { \
        const uint8_t want_[] = { __VA_ARGS__ }; \
        expect(qts, ch, #__VA_ARGS__, want_, sizeof(want_)); \
    } while (0)

static void key(QTestState *qts, const char *name, bool down)
{
    qtest_qmp_assert_success(qts,
        "{'execute':'input-send-event','arguments':{'events':"
        "[{'type':'key','data':{'down':%i,'key':"
        "{'type':'qcode','data':%s}}}]}}", down, name);
}

static void tap(QTestState *qts, const char *name)
{
    key(qts, name, true);
    key(qts, name, false);
}

static void host_sends(QTestState *qts, int channel, uint8_t byte)
{
    qtest_writeb(qts, data(channel), byte);
}

static int64_t prop(QTestState *qts, const char *path, const char *name)
{
    QDict *rsp = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                           "{'path':%s,'property':%s}}", path, name);
    int64_t value;

    g_assert_true(qdict_haskey(rsp, "return"));
    value = qobject_type(qdict_get(rsp, "return")) == QTYPE_QBOOL ?
            qdict_get_bool(rsp, "return") : qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return value;
}

static void test_configuration_reply(const void *machine)
{
    QTestState *qts = start(machine);

    expect_none(qts, KEYBOARD);
    host_sends(qts, KEYBOARD, 0x10);
    EXPECT(qts, KEYBOARD, 0x6e, 0x00);
    qtest_qmp_assert_success(qts, "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'dip','value':9}}", KBD_PATH);
    host_sends(qts, KEYBOARD, 0x90);
    EXPECT(qts, KEYBOARD, 0x6e, 0x09);
    qtest_qmp_assert_success(qts, "{'execute':'qom-set','arguments':"
        "{'path':%s,'property':'legacy','value':true}}", KBD_PATH);
    host_sends(qts, KEYBOARD, 0x10);
    EXPECT(qts, KEYBOARD, 0xaa);
    qtest_quit(qts);
}

static void test_press_and_release(const void *machine)
{
    QTestState *qts = start(machine);

    key(qts, "q", true);
    key(qts, "q", true);
    EXPECT(qts, KEYBOARD, 0x09);
    key(qts, "q", false);
    key(qts, "q", false);
    EXPECT(qts, KEYBOARD, 0x89);
    /* Keys the keyboard lacks send nothing. */
    tap(qts, "menu");
    tap(qts, "less");
    expect_none(qts, KEYBOARD);
    qtest_quit(qts);
}

static void test_key_numbers(const void *machine)
{
    static const struct {
        const char *qcode;
        uint8_t number;
    } keys[] = {
        { "ctrl", 2 }, { "caps_lock", 3 }, { "shift_r", 4 }, { "shift", 5 },
        { "esc", 6 }, { "1", 7 }, { "tab", 8 }, { "q", 9 }, { "a", 10 },
        { "2", 13 }, { "semicolon", 42 }, { "grave_accent", 54 },
        { "apostrophe", 49 }, { "ret", 50 }, { "backslash", 56 },
        { "kp_1", 57 }, { "kp_0", 58 }, { "backspace", 60 }, { "delete", 61 },
        { "left", 72 }, { "down", 73 }, { "right", 79 }, { "up", 80 },
        { "kp_enter", 81 }, { "spc", 82 }, { "alt", 83 }, { "alt_r", 84 },
        { "ctrl_r", 85 }, { "f1", 86 }, { "f12", 97 }, { "print", 98 },
        { "sysrq", 98 }, { "scroll_lock", 99 }, { "pause", 100 },
        { "insert", 101 }, { "home", 102 }, { "pgup", 103 }, { "end", 104 },
        { "pgdn", 105 }, { "num_lock", 106 }, { "kp_divide", 107 },
        { "kp_multiply", 108 }, { "kp_add", 109 },
    };
    QTestState *qts = start(machine);

    for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
        tap(qts, keys[i].qcode);
        g_test_message("%s", keys[i].qcode);
        EXPECT(qts, KEYBOARD, keys[i].number, keys[i].number | 0x80);
    }
    qtest_quit(qts);
}

static void test_control_bytes(const void *machine)
{
    QTestState *qts = start(machine);

    host_sends(qts, KEYBOARD, 0x22);
    g_assert_cmpint(prop(qts, KBD_PATH, "short-beeps"), ==, 1);
    g_assert_cmpint(prop(qts, KBD_PATH, "lamps"), ==, 1);
    host_sends(qts, KEYBOARD, 0x44);
    g_assert_cmpint(prop(qts, KBD_PATH, "long-beeps"), ==, 1);
    g_assert_cmpint(prop(qts, KBD_PATH, "lamps"), ==, 2);
    /* Group 1 lamps add to group 0's: Scroll Lock and L1 to L4. */
    host_sends(qts, KEYBOARD, 0x7d);
    g_assert_cmpint(prop(qts, KBD_PATH, "lamps"), ==, 0x7c | 2);
    host_sends(qts, KEYBOARD, 0x01);
    host_sends(qts, KEYBOARD, 0x00);
    g_assert_cmpint(prop(qts, KBD_PATH, "lamps"), ==, 0);
    g_assert_cmpint(prop(qts, KBD_PATH, "auto-repeat"), ==, 0);
    host_sends(qts, KEYBOARD, 0x80);
    g_assert_cmpint(prop(qts, KBD_PATH, "auto-repeat"), ==, 1);
    expect_none(qts, KEYBOARD);
    qtest_system_reset(qts);
    g_assert_cmpint(prop(qts, KBD_PATH, "auto-repeat"), ==, 0);
    qtest_quit(qts);
}

static void test_auto_repeat(const void *machine)
{
    QTestState *qts = start(machine);

    /* Without bit 7 a held key sends one byte. */
    key(qts, "q", true);
    qtest_clock_step(qts, 2000 * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x09);
    key(qts, "q", false);
    EXPECT(qts, KEYBOARD, 0x89);

    host_sends(qts, KEYBOARD, 0x80);
    key(qts, "q", true);
    qtest_clock_step(qts, (REPEAT_MS - 1) * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x09);
    qtest_clock_step(qts, 2 * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x09);
    /* 28 a second: the next one is 35.7 ms after the last. */
    qtest_clock_step(qts, 34 * 1000000LL);
    expect_none(qts, KEYBOARD);
    qtest_clock_step(qts, 2 * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x09);
    /* Another key takes over, and a release stops it. */
    key(qts, "w", true);
    qtest_clock_step(qts, REPEAT_MS * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x0f, 0x0f);
    key(qts, "w", false);
    qtest_clock_step(qts, 1000 * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x8f);
    /* A modifier does not repeat, and bit 7 clear stops a repeat. */
    key(qts, "shift", true);
    qtest_clock_step(qts, 1000 * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x05);
    key(qts, "e", true);
    qtest_clock_step(qts, (REPEAT_MS + 1) * 1000000LL);
    host_sends(qts, KEYBOARD, 0x00);
    qtest_clock_step(qts, 1000 * 1000000LL);
    EXPECT(qts, KEYBOARD, 0x10, 0x10);
    qtest_quit(qts);
}

static void test_backpressure(const void *machine)
{
    static const char *const names[] = { "q", "w", "e", "r", "t", "y" };
    QTestState *qts = start(machine);

    /* The controller holds three bytes; the rest wait in the device. */
    for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
        key(qts, names[i], true);
    }
    EXPECT(qts, KEYBOARD, 0x09, 0x0f, 0x10, 0x17, 0x18, 0x1f);
    qtest_quit(qts);
}

static void mouse_events(QTestState *qts, int x, int y, int buttons)
{
    qtest_qmp_assert_success(qts,
        "{'execute':'input-send-event','arguments':{'events':["
        "{'type':'rel','data':{'axis':'x','value':%d}},"
        "{'type':'rel','data':{'axis':'y','value':%d}},"
        "{'type':'btn','data':{'button':'left','down':%i}},"
        "{'type':'btn','data':{'button':'middle','down':%i}},"
        "{'type':'btn','data':{'button':'right','down':%i}}]}}",
        x, y, !!(buttons & 1), !!(buttons & 2), !!(buttons & 4));
}

static void test_mouse_packets(const void *machine)
{
    /* The driver's table from the sync byte's low bits to the down mask. */
    static const uint8_t table[8] = { 7, 3, 5, 1, 6, 2, 4, 0 };
    QTestState *qts = start(machine);

    mouse_events(qts, 5, 3, 0);
    EXPECT(qts, MOUSE, 0x87, 5, 0xfd, 0, 0);
    qtest_clock_step(qts, LINE_NS);
    mouse_events(qts, -7, -2, 0);
    EXPECT(qts, MOUSE, 0x87, 0xf9, 2, 0, 0);
    for (int buttons = 0; buttons < 8; buttons++) {
        g_autoptr(GByteArray) packet = NULL;

        qtest_clock_step(qts, LINE_NS);
        mouse_events(qts, 0, 0, buttons);
        packet = drain(qts, MOUSE);
        if (buttons == 0) {
            /* No change from the last state: no packet. */
            g_assert_cmpint(packet->len, ==, 0);
            continue;
        }
        g_assert_cmpint(packet->len, ==, 5);
        g_assert_cmphex(packet->data[0] & 0xf8, ==, 0x80);
        g_assert_cmpint(table[packet->data[0] & 7], ==, buttons);
        g_assert_cmpmem(packet->data + 1, 4, "\0\0\0\0", 4);
    }
    qtest_quit(qts);
}

static void test_mouse_rate_and_split(const void *machine)
{
    QTestState *qts = start(machine);
    int sum_x = 0, sum_y = 0, packets = 0;

    /* One packet a line time; the rest of the motion adds up. */
    mouse_events(qts, 300, 500, 0);
    mouse_events(qts, 1, 1, 0);
    for (int i = 0; i < 10; i++) {
        g_autoptr(GByteArray) p = drain(qts, MOUSE);

        g_assert_cmpint(p->len % 5, ==, 0);
        g_assert_cmpint(p->len, <=, 5);
        if (p->len) {
            packets++;
            g_assert_cmphex(p->data[0] & 0xf8, ==, 0x80);
            for (int b = 1; b < 5; b++) {
                g_assert_false(p->data[b] >= 0x80 && p->data[b] <= 0x87);
            }
            sum_x += (int8_t)p->data[1] + (int8_t)p->data[3];
            sum_y += (int8_t)p->data[2] + (int8_t)p->data[4];
        }
        qtest_clock_step(qts, LINE_NS);
    }
    /* Positive Y is up: the host's 500 down is -500. */
    g_assert_cmpint(sum_x, ==, 301);
    g_assert_cmpint(sum_y, ==, -501);
    g_assert_cmpint(packets, ==, 3);
    qtest_quit(qts);
}

static void test_mouse_backpressure(const void *machine)
{
    QTestState *qts = start(machine);

    /* An unread packet blocks the next; its motion is kept. */
    mouse_events(qts, 4, 0, 0);
    qtest_clock_step(qts, LINE_NS);
    mouse_events(qts, 6, 0, 0);
    qtest_clock_step(qts, LINE_NS);
    EXPECT(qts, MOUSE, 0x87, 4, 0, 0, 0, 0x87, 6, 0, 0, 0);
    qtest_quit(qts);
}

/* A keyboard byte or a mouse packet raises INT2 local 0 bit 5 until read. */
static void test_interrupt(const void *machine)
{
    QTestState *qts = start(machine);

    for (int channel = 0; channel < 2; channel++) {
        /* Interrupt on every received character, and the master enable. */
        qtest_writeb(qts, ctrl(channel), 1);
        qtest_writeb(qts, ctrl(channel), 0x10);
    }
    qtest_writeb(qts, ctrl(KEYBOARD), 9);
    qtest_writeb(qts, ctrl(KEYBOARD), 0x08);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    tap(qts, "q");
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==,
                    SERIAL_BIT);
    g_byte_array_unref(drain(qts, KEYBOARD));
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    mouse_events(qts, 5, 3, 0);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==,
                    SERIAL_BIT);
    g_byte_array_unref(drain(qts, MOUSE));
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & SERIAL_BIT, ==, 0);
    qtest_quit(qts);
}

static void add(const char *name, void (*fn)(const void *))
{
    static const struct {
        const char *label;
        const char *args;
    } boards[] = {
        { "r4000", "indigo" },
        { "r3000a", "indigo -cpu R3000A" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(boards); i++) {
        g_autofree char *path = g_strdup_printf("/sgi-kbd-mouse/%s/%s",
                                                boards[i].label, name);

        qtest_add_data_func(path, boards[i].args, fn);
    }
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-kbd-mouse-XXXXXX", NULL);
    add("configuration-reply", test_configuration_reply);
    add("press-and-release", test_press_and_release);
    add("key-numbers", test_key_numbers);
    add("control-bytes", test_control_bytes);
    add("auto-repeat", test_auto_repeat);
    add("backpressure", test_backpressure);
    add("mouse-packets", test_mouse_packets);
    add("mouse-rate-and-split", test_mouse_rate_and_split);
    add("mouse-backpressure", test_mouse_backpressure);
    add("interrupt", test_interrupt);
    ret = g_test_run();
    {
        g_autofree char *path = g_build_filename(tmpdir, "spin.bin", NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
