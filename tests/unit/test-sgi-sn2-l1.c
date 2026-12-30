/* SPDX-License-Identifier: BSD-3-Clause */
#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/core/cpu.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "chardev/char.h"
#include "chardev/char-fe.h"
#include "io/channel-buffer.h"
#include "migration/qemu-file.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-char.h"
#include "qapi/qapi-types-char.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "qemu/rcu.h"
#include "monitor/monitor.h"
#include "net/net.h"
#include "qemu/audio.h"
#include "system/blockdev.h"
#include "system/cpus.h"
#include "system/rtc.h"
#include "system/runstate.h"

/* The device must not reach monitor, audio, net or block services. */
int monitor_fd_param(Monitor *mon, const char *fdname, Error **errp)
{
    g_assert_not_reached();
}

/* hw/core/qdev-properties-system.c defines every property kind together. */
AudioBackend *audio_be_by_name(const char *name, Error **errp)
{
    g_assert_not_reached();
}

const char *audio_be_get_id(AudioBackend *be)
{
    g_assert_not_reached();
}

int qemu_find_net_clients_except(const char *id, NetClientState **ncs,
                                 NetClientDriver type, int max)
{
    return 0;
}

void blockdev_auto_del(BlockBackend *blk)
{
    g_assert_not_reached();
}

/* The RTC clock reads 2026-11-17 12:34:56 UTC plus the L1's offset. */
void qemu_get_timedate(struct tm *tm, time_t offset)
{
    time_t t = 1794918896 + offset;

    gmtime_r(&t, tm);
}

/* Reset and shutdown requests, counted instead of acted on. */
static unsigned reset_requests, shutdown_requests;

void qemu_system_reset_request(ShutdownCause reason)
{
    reset_requests++;
}

void qemu_system_shutdown_request(ShutdownCause reason)
{
    shutdown_requests++;
}

/* Fixed vectors: no PPP address/control prefix, FCS complemented, low first. */
static const uint8_t identity[] = {
    0x7e, 0x02, 0x0f, 0xff, 0xf0, 0x06, 0x00, 0x03, 0x00,
    0x96, 0x92, 0x7e,
};
static const uint8_t typed[] = {
    0x7e, 0x1f, 0x0f, 0xff, 0xf0, 0x06, 0x00, 0x06, 0x03,
    0x00, 0x12, 0x34, 0x7d, 0x5e, 0x7d, 0x5d, 0x01, 0x68,
    0x69, 0x00, 0x83, 0x7d, 0x5e, 0x7d, 0x5d, 0x00, 0x6d,
    0x35, 0x7e,
};

typedef struct Fixture {
    DeviceState *dev;
    CharFrontend uart;
    GByteArray *rx;
    int room;
    bool limited;
    char *dir;
    char *path;
} Fixture;

static int can_read(void *opaque)
{
    Fixture *f = opaque;

    return f->room;
}

static void receive(void *opaque, const uint8_t *buf, int len)
{
    Fixture *f = opaque;

    g_byte_array_append(f->rx, buf, len);
    if (f->limited) {
        f->room = MAX(0, f->room - len);
    }
}

/* A small room stands for a 16550 receive FIFO the guest has not drained. */
static void set_room(Fixture *f, int room)
{
    f->room = room;
    f->limited = room < 4096;
}

static void start_log(Fixture *f)
{
    f->dir = g_dir_make_tmp("test-sgi-sn2-l1.XXXXXX", NULL);
    g_assert_nonnull(f->dir);
    f->path = g_build_filename(f->dir, "log", NULL);
    qemu_set_log_filename_flags(f->path, LOG_UNIMP | LOG_GUEST_ERROR,
                                &error_abort);
}

static bool two_cpus;

static void setup_node(Fixture *f, bool placed)
{
    f->rx = g_byte_array_new();
    f->room = 4096;
    f->dev = qdev_new(TYPE_SGI_L1_SN2);
    if (two_cpus) {
        qdev_prop_set_uint32(f->dev, "cpus", 2);
    }
    if (placed) {
        qdev_prop_set_uint32(f->dev, "rack", 3);
        qdev_prop_set_uint32(f->dev, "bay", 2);
        qdev_prop_set_uint32(f->dev, "partition", 5);
    }
    qdev_realize(f->dev, NULL, &error_abort);
    device_cold_reset(f->dev);
    qemu_chr_fe_init(&f->uart, sgi_l1_sn2_link(SGI_L1_SN2(f->dev)),
                     &error_abort);
    qemu_chr_fe_set_handlers(&f->uart, can_read, receive, NULL, NULL,
                             f, NULL, true);
    g_assert_true(qemu_chr_fe_backend_open(&f->uart));
    start_log(f);
}

static void setup(Fixture *f, gconstpointer data)
{
    setup_node(f, false);
}

static void setup_placed(Fixture *f, gconstpointer data)
{
    setup_node(f, true);
}

static void setup_two_cpus(Fixture *f, gconstpointer data)
{
    two_cpus = true;
    setup_node(f, false);
    two_cpus = false;
}

static char *read_log(Fixture *f)
{
    char *text = NULL;

    qemu_set_log_filename_flags(NULL, 0, &error_abort);
    drain_call_rcu();
    g_assert_true(g_file_get_contents(f->path, &text, NULL, NULL));
    return text;
}

static void teardown(Fixture *f, gconstpointer data)
{
    qemu_set_log_filename_flags(NULL, 0, &error_abort);
    drain_call_rcu();
    /* Every reply must have been checked by its test. */
    g_assert_cmpuint(f->rx->len, ==, 0);
    g_byte_array_free(f->rx, true);
    qdev_unrealize(f->dev);
    g_assert_false(qemu_chr_fe_backend_open(&f->uart));
    qemu_chr_fe_deinit(&f->uart, false);
    object_unparent(OBJECT(f->dev));
    object_unref(OBJECT(f->dev));
    g_remove(f->path);
    g_rmdir(f->dir);
    g_free(f->path);
    g_free(f->dir);
}

static void send_bytes(Fixture *f, const uint8_t *bytes, unsigned len)
{
    g_assert_cmpint(qemu_chr_fe_write_all(&f->uart, bytes, len), ==, len);
}

static void expect_count(const char *text, const char *needle, unsigned count)
{
    unsigned n = 0;

    for (const char *p = text; (p = strstr(p, needle)); p += strlen(needle)) {
        n++;
    }
    g_assert_cmpuint(n, ==, count);
}

/* Test encoder uses the non-reflected polynomial and reverses each byte. */
static uint8_t reverse_byte(uint8_t v)
{
    v = (v >> 4) | (v << 4);
    v = ((v & 0xcc) >> 2) | ((v & 0x33) << 2);
    return ((v & 0xaa) >> 1) | ((v & 0x55) << 1);
}

static void append_escaped(GByteArray *wire, uint8_t byte)
{
    if (byte == 0x7e || byte == 0x7d) {
        uint8_t escape = 0x7d;

        g_byte_array_append(wire, &escape, 1);
        byte ^= 0x20;
    }
    g_byte_array_append(wire, &byte, 1);
}

static GByteArray *encode(const uint8_t *payload, unsigned len)
{
    GByteArray *wire = g_byte_array_new();
    uint8_t flag = 0x7e;
    uint16_t crc = 0xffff;

    g_byte_array_append(wire, &flag, 1);
    for (unsigned i = 0; i < len; i++) {
        crc ^= reverse_byte(payload[i]) << 8;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
        }
        append_escaped(wire, payload[i]);
    }
    append_escaped(wire, reverse_byte(crc >> 8) ^ 0xff);
    append_escaped(wire, reverse_byte(crc) ^ 0xff);
    g_byte_array_append(wire, &flag, 1);
    return wire;
}

static void send_packet(Fixture *f, const uint8_t *p, unsigned len)
{
    g_autoptr(GByteArray) wire = encode(p, len);

    send_bytes(f, wire->data, wire->len);
}

static void expect_wire(Fixture *f, const uint8_t *wire, unsigned len)
{
    g_assert_cmpuint(f->rx->len, >=, len);
    g_assert_cmpmem(f->rx->data, len, wire, len);
    g_byte_array_remove_range(f->rx, 0, len);
}

static void expect_reply(Fixture *f, const uint8_t *payload, unsigned len)
{
    g_autoptr(GByteArray) wire = encode(payload, len);

    expect_wire(f, wire->data, wire->len);
}

static void expect_status(Fixture *f, int32_t status)
{
    uint8_t reply[6] = { 0x25 };

    stl_be_p(reply + 1, status);
    expect_reply(f, reply, sizeof(reply));
}

static unsigned put_int(uint8_t *p, uint32_t value)
{
    p[0] = 0;
    stl_be_p(p + 1, value);
    return 5;
}

static unsigned put_string(uint8_t *p, const char *text)
{
    p[0] = 1;
    strcpy((char *)p + 1, text);
    return strlen(text) + 2;
}

/* A task-6 request as the PROM builds it: destination 0x0ffff006. */
static void send_request_to(Fixture *f, uint8_t index, uint8_t controller,
                            uint16_t code, unsigned count,
                            const uint8_t *args, unsigned len)
{
    uint8_t p[130] = { index, controller << 4 | 0x0f, 0xff, 0xf0, 0x06 };

    stw_be_p(p + 5, code);
    p[7] = count;
    memcpy(p + 8, args, len);
    send_packet(f, p, 8 + len);
}

static void send_request(Fixture *f, uint8_t index, uint16_t code,
                         unsigned count, const uint8_t *args, unsigned len)
{
    send_request_to(f, index, 0, code, count, args, len);
}

/* The reply to the identity vector's request 0x0003 at index 2. */
static void expect_identity_reply(Fixture *f)
{
    static const uint8_t reply[] = { 0x22, 0, 0, 0, 0, 2,
                                     0, 0, 0, 0, 0x41, 0, 0, 0, 0, 'O' };

    expect_reply(f, reply, sizeof(reply));
}

/* Three arguments to an EEPROM read, which needs four: the L1 says -100. */
static void expect_typed_reply(Fixture *f)
{
    static const uint8_t reply[] = { 0x3f, 0xff, 0xff, 0xff, 0x9c, 0 };

    expect_reply(f, reply, sizeof(reply));
}

static void test_vectors(Fixture *f, gconstpointer data)
{
    static const uint8_t payload[] = { 2, 15, 255, 240, 6, 0, 3, 0 };
    g_autoptr(GByteArray) wire = encode(payload, sizeof(payload));
    g_autofree char *log = NULL;

    g_assert_cmpmem(wire->data, wire->len, identity, sizeof(identity));
    send_bytes(f, identity, sizeof(identity));
    /* Feed an escape pair across separate writes, as a UART does. */
    for (unsigned i = 0; i < sizeof(typed); i++) {
        send_bytes(f, typed + i, 1);
    }
    log = read_log(f);
    expect_count(log, "unsupported request", 0);
    expect_identity_reply(f);
    expect_typed_reply(f);
    expect_count(log, "invalid", 0);
}

static void test_crc_and_recovery(Fixture *f, gconstpointer data)
{
    uint8_t bad[sizeof(identity)];
    g_autofree char *log = NULL;

    memcpy(bad, identity, sizeof(bad));
    bad[9] ^= 1;
    send_bytes(f, bad, sizeof(bad));
    /* The closing flag also opens the next packet. */
    send_bytes(f, identity + 1, sizeof(identity) - 1);
    log = read_log(f);
    expect_count(log, "invalid frame", 1);
    expect_count(log, "unsupported request", 0);
    expect_identity_reply(f);
}

static void test_malformed_arguments(Fixture *f, gconstpointer data)
{
    uint8_t p[14] = { 0, 15, 255, 240, 6, 0, 6, 1 };
    g_autofree char *log = NULL;

    send_packet(f, p, 6); /* short header */
    send_packet(f, p, 8); /* missing type */
    p[8] = 0;
    send_packet(f, p, 12); /* short integer */
    p[8] = 1;
    memset(p + 9, 'x', 5);
    send_packet(f, p, sizeof(p)); /* unterminated string */
    p[8] = 0x86;
    send_packet(f, p, sizeof(p)); /* short indirect */
    p[8] = 2;
    send_packet(f, p, sizeof(p)); /* unknown type */
    p[7] = 0;
    send_packet(f, p, 9); /* trailing byte */
    send_bytes(f, identity, sizeof(identity));
    log = read_log(f);
    expect_count(log, "short request", 1);
    expect_count(log, "malformed arguments", 6);
    expect_count(log, "unsupported request", 0);
    expect_identity_reply(f);
}

/* The PROM's third request has no argument count: header, address, code. */
static void test_request_without_a_count(Fixture *f, gconstpointer data)
{
    static const uint8_t observed[] = {
        0x7e, 0x05, 0x0f, 0xff, 0xf0, 0x06, 0x00, 0x03, 0x69, 0x27, 0x7e,
    };
    static const uint8_t reply[] = { 0x25, 0, 0, 0, 0, 2,
                                     0, 0, 0, 0, 0x41, 0, 0, 0, 0, 'O' };
    static const uint8_t p[] = { 5, 0x0f, 0xff, 0xf0, 0x06, 0x00 };
    g_autoptr(GByteArray) wire = encode(observed + 1, 7);
    g_autofree char *log = NULL;

    g_assert_cmpmem(wire->data, wire->len, observed, sizeof(observed));
    send_bytes(f, observed, sizeof(observed));
    expect_reply(f, reply, sizeof(reply));
    send_packet(f, p, sizeof(p));  /* one byte short of the code */
    log = read_log(f);
    expect_count(log, "short request", 1);
    expect_count(log, "unsupported request", 0);
}

static void test_length_limit(Fixture *f, gconstpointer data)
{
    /* Console text (class 2), as the PROM sends it: 128 payload bytes fit. */
    uint8_t p[129] = { 0x40 };
    g_autofree char *log = NULL;

    memset(p + 1, 'x', sizeof(p) - 1);
    send_packet(f, p, 128);
    send_packet(f, p, 129);
    send_bytes(f, identity, sizeof(identity));
    log = read_log(f);
    expect_count(log, "unsupported class=2", 1);
    expect_count(log, "invalid frame", 1);
    expect_identity_reply(f);
}

static void test_flags(Fixture *f, gconstpointer data)
{
    static const uint8_t noise[] = { 0x7d, 1, 2, 0x7e, 0x7e, 0x7d, 0x7e,
                                     1, 0x7e };
    g_autofree char *log = NULL;

    send_bytes(f, noise, sizeof(noise));
    send_bytes(f, identity, sizeof(identity));
    log = read_log(f);
    expect_count(log, "invalid frame", 2);
    expect_count(log, "unsupported request", 0);
    expect_identity_reply(f);
}

static void test_classes_and_chunks(Fixture *f, gconstpointer data)
{
    uint8_t p[] = { 0x42, 'h', 'i' };
    uint8_t chunk[] = { 0, 15, 255, 240, 6, 0x30, 1, 0xff };
    g_autofree char *log = NULL;

    send_packet(f, p, sizeof(p));
    send_packet(f, chunk, sizeof(chunk));
    send_bytes(f, identity, sizeof(identity));
    log = read_log(f);
    g_assert_nonnull(strstr(log, "unsupported class=2 index=2 length=3"));
    g_assert_nonnull(strstr(log, "unsupported chunk code=0x3001"));
    expect_count(log, "malformed", 0);
    expect_count(log, "unsupported request", 0);
    expect_identity_reply(f);
}

/* An SN2 L1 with a ringbuf console, and its node UART end taking replies. */
static Chardev *console_setup(Fixture *f, const char *id, ChardevRingbuf *ring,
                              ChardevBackend *backend)
{
    Chardev *chr;

    backend->u.ringbuf.data = ring;
    chr = qemu_chardev_new(id, TYPE_CHARDEV_RINGBUF, backend, NULL,
                           &error_abort);
    f->rx = g_byte_array_new();
    f->dev = qdev_new(TYPE_SGI_L1_SN2);
    qdev_prop_set_chr(f->dev, "chardev", chr);
    qdev_realize(f->dev, NULL, &error_abort);
    device_cold_reset(f->dev);
    qemu_chr_fe_init(&f->uart, sgi_l1_sn2_link(SGI_L1_SN2(f->dev)),
                     &error_abort);
    qemu_chr_fe_set_handlers(&f->uart, can_read, receive, NULL, NULL,
                             f, NULL, true);
    return chr;
}

/* A console frame (class 2) goes to the chardev as plain text. */
static void test_console_text(void)
{
    uint8_t frame[] = { 0x40, 'P', 'O', 'D', '>', ' ' };
    ChardevRingbuf ring = { .has_size = true, .size = 64 };
    ChardevBackend backend = { .type = CHARDEV_BACKEND_KIND_RINGBUF };
    Chardev *chr;
    Fixture f = { .room = 4096 };
    g_autofree char *text = NULL;

    chr = console_setup(&f, "sn2-console", &ring, &backend);
    static const uint8_t typed_a[] = { 0x7e, 0x00, 0x61, 0xc8, 0x7d, 0x5d,
                                       0x7e };

    send_packet(&f, frame, sizeof(frame));
    text = qmp_ringbuf_read("sn2-console", 64, false, 0, &error_abort);
    g_assert_cmpstr(text, ==, "POD> ");
    g_assert_cmpuint(f.rx->len, ==, 0);
    /* A typed character goes to the node as one frame with the same index. */
    qemu_chr_be_write(chr, (uint8_t *)"a", 1);
    g_assert_cmpuint(f.rx->len, ==, sizeof(typed_a));
    g_assert_cmpmem(f.rx->data, f.rx->len, typed_a, sizeof(typed_a));
    g_byte_array_set_size(f.rx, 0);
    /* Output on index 5 retargets the input; a reset takes it back to 0. */
    frame[0] = 0x45;
    send_packet(&f, frame, sizeof(frame));
    qemu_chr_be_write(chr, (uint8_t *)"a", 1);
    g_assert_cmpmem(f.rx->data + 1, 1, "\x05", 1);
    g_byte_array_set_size(f.rx, 0);
    device_cold_reset(f.dev);
    qemu_chr_be_write(chr, (uint8_t *)"a", 1);
    g_assert_cmpmem(f.rx->data, f.rx->len, typed_a, sizeof(typed_a));
    g_byte_array_set_size(f.rx, 0);
    g_byte_array_free(f.rx, true);
    qdev_unrealize(f.dev);
    qemu_chr_fe_deinit(&f.uart, false);
    object_unparent(OBJECT(f.dev));
    object_unparent(OBJECT(chr));
}

/* Console text reaches the chardev unchanged for every byte value. */
static void test_console_bytes(void)
{
    ChardevRingbuf ring = { .has_size = true, .size = 512 };
    ChardevBackend backend = { .type = CHARDEV_BACKEND_KIND_RINGBUF };
    Chardev *chr;
    Fixture f = { .room = 4096 };
    g_autofree char *text = NULL;
    g_autofree guchar *raw = NULL;
    gsize raw_len;

    chr = console_setup(&f, "sn2-bytes", &ring, &backend);

    for (unsigned base = 0; base < 256; base += 64) {
        uint8_t frame[65] = { 0x40 };

        for (unsigned i = 0; i < 64; i++) {
            frame[1 + i] = base + i;
        }
        send_packet(&f, frame, sizeof(frame));
    }
    text = qmp_ringbuf_read("sn2-bytes", 512, true, DATA_FORMAT_BASE64,
                            &error_abort);
    raw = g_base64_decode(text, &raw_len);
    g_assert_cmpuint(raw_len, ==, 256);
    for (unsigned i = 0; i < 256; i++) {
        g_assert_cmpuint(raw[i], ==, i);
    }
    g_byte_array_free(f.rx, true);
    qdev_unrealize(f.dev);
    qemu_chr_fe_deinit(&f.uart, false);
    object_unparent(OBJECT(f.dev));
    object_unparent(OBJECT(chr));
}

/* The PROM's full frames, 127 text bytes each, all arrive: 4 KiB of text. */
static void test_console_full_frames(void)
{
    ChardevRingbuf ring = { .has_size = true, .size = 8192 };
    ChardevBackend backend = { .type = CHARDEV_BACKEND_KIND_RINGBUF };
    Chardev *chr;
    Fixture f = { .room = 4096 };
    g_autofree char *text = NULL;
    GString *want = g_string_new(NULL);

    chr = console_setup(&f, "sn2-full", &ring, &backend);

    for (unsigned n = 0; n < 33; n++) {
        uint8_t frame[128] = { 0x44 };

        for (unsigned i = 0; i < 127; i++) {
            frame[1 + i] = 'a' + (n + i) % 26;
            g_string_append_c(want, frame[1 + i]);
        }
        send_packet(&f, frame, sizeof(frame));
    }
    text = qmp_ringbuf_read("sn2-full", 8192, false, 0, &error_abort);
    g_assert_cmpstr(text, ==, want->str);
    g_assert_cmpuint(want->len, ==, 33 * 127);
    g_string_free(want, true);
    g_byte_array_free(f.rx, true);
    qdev_unrealize(f.dev);
    qemu_chr_fe_deinit(&f.uart, false);
    object_unparent(OBJECT(f.dev));
    object_unparent(OBJECT(chr));
}

/* A console reader that stops reading: every write is refused with EAGAIN. */
#define TYPE_STALL_CHR "chardev-sn2-stall"
OBJECT_DECLARE_SIMPLE_TYPE(StallChr, STALL_CHR)
struct StallChr {
    Chardev parent_obj;
};
static bool stall_refuses;
static GString *stall_got;

static int stall_chr_write(Chardev *chr, const uint8_t *buf, int len)
{
    if (stall_refuses) {
        errno = EAGAIN;
        return -1;
    }
    g_string_append_len(stall_got, (const char *)buf, len);
    return len;
}

static gboolean stall_src_prepare(GSource *src, gint *timeout)
{
    *timeout = -1;
    return !stall_refuses;
}

static gboolean stall_src_dispatch(GSource *src, GSourceFunc cb, gpointer data)
{
    return ((FEWatchFunc)cb)(NULL, G_IO_OUT, data);
}

static GSource *stall_chr_add_watch(Chardev *chr, GIOCondition cond)
{
    static GSourceFuncs funcs = {
        .prepare = stall_src_prepare,
        .dispatch = stall_src_dispatch,
    };

    return g_source_new(&funcs, sizeof(GSource));
}

static void stall_chr_class_init(ObjectClass *klass, const void *data)
{
    CHARDEV_CLASS(klass)->chr_write = stall_chr_write;
    CHARDEV_CLASS(klass)->chr_add_watch = stall_chr_add_watch;
}

static const TypeInfo stall_chr_info = {
    .name = TYPE_STALL_CHR,
    .parent = TYPE_CHARDEV,
    .instance_size = sizeof(StallChr),
    .class_init = stall_chr_class_init,
};

static unsigned stall_log_lines(const char *path)
{
    g_autofree char *log = NULL;
    const char *p;
    unsigned lines = 0;

    g_assert_true(g_file_get_contents(path, &log, NULL, NULL));
    for (p = log; (p = strstr(p, "console reader is not draining")); p++) {
        lines++;
    }
    return lines;
}

/*
 * A console client that stops reading must not freeze the machine: queued text
 * arrives in order after it reads again, and each stall logs its drop once.
 */
static void test_console_reader_stalls(void)
{
    Chardev *chr = qemu_chardev_new("sn2-stall", TYPE_STALL_CHR, NULL, NULL,
                                    &error_abort);
    Fixture f = { .room = 4096 };
    g_autofree char *dir = g_dir_make_tmp("sn2-stall-XXXXXX", NULL);
    g_autofree char *log_path = g_build_filename(dir, "log", NULL);
    sigset_t alarm_set;

    g_assert_nonnull(dir);
    qemu_set_log_filename(log_path, &error_abort);
    qemu_set_log(LOG_GUEST_ERROR, &error_abort);
    stall_got = g_string_new(NULL);
    f.rx = g_byte_array_new();
    f.dev = qdev_new(TYPE_SGI_L1_SN2);
    qdev_prop_set_chr(f.dev, "chardev", chr);
    qdev_realize(f.dev, NULL, &error_abort);
    device_cold_reset(f.dev);
    qemu_chr_fe_init(&f.uart, sgi_l1_sn2_link(SGI_L1_SN2(f.dev)),
                     &error_abort);
    qemu_chr_fe_set_handlers(&f.uart, can_read, receive, NULL, NULL,
                             &f, NULL, true);

    /* The old code waited here for ever; fail instead of hanging. */
    sigemptyset(&alarm_set);
    sigaddset(&alarm_set, SIGALRM);
    pthread_sigmask(SIG_UNBLOCK, &alarm_set, NULL);
    alarm(30);
    for (unsigned stall = 1; stall <= 2; stall++) {
        GString *sent = g_string_new(NULL);
        unsigned base = stall_got->len;
        unsigned queued;

        stall_refuses = true;
        for (unsigned n = 0; n < 4000; n++) {
            uint8_t frame[128] = { 0x44 };

            for (unsigned i = 0; i < 127; i++) {
                frame[1 + i] = 'a' + (n + i) % 26;
                g_string_append_c(sent, frame[1 + i]);
            }
            send_packet(&f, frame, sizeof(frame));
        }
        g_assert_cmpuint(stall_got->len, ==, base);

        /* The reader wakes: the bounded queue (overflowed) drains in order. */
        stall_refuses = false;
        while (g_main_context_iteration(NULL, false)) {
        }
        queued = stall_got->len - base;
        g_assert_cmpuint(queued, >, 0);
        g_assert_cmpuint(queued, <, sent->len);
        g_assert_cmpmem(stall_got->str + base, queued, sent->str, queued);
        g_assert_cmpuint(stall_log_lines(log_path), ==, stall);

        /* Output after a drain goes straight through again. */
        {
            uint8_t frame[] = { 0x44, 'o', 'k' };

            send_packet(&f, frame, sizeof(frame));
        }
        g_assert_cmpuint(stall_got->len, ==, base + queued + 2);
        g_assert_cmpmem(stall_got->str + base + queued, 2, "ok", 2);
        g_string_free(sent, true);
    }
    alarm(0);

    qemu_set_log(0, &error_abort);
    g_unlink(log_path);
    g_rmdir(dir);
    g_string_free(stall_got, true);
    g_byte_array_free(f.rx, true);
    qdev_unrealize(f.dev);
    qemu_chr_fe_deinit(&f.uart, false);
    object_unparent(OBJECT(f.dev));
    object_unparent(OBJECT(chr));
}

/* Ctrl-T enters the operator's L1 mode, where "pwr d" shuts the machine down. */
static void test_operator_mode(void)
{
    ChardevRingbuf ring = { .has_size = true, .size = 64 };
    ChardevBackend backend = { .type = CHARDEV_BACKEND_KIND_RINGBUF };
    Chardev *chr;
    Fixture f = { .room = 4096 };
    unsigned downs = shutdown_requests;
    static const uint8_t typed_a[] = { 0x7e, 0x00, 0x61, 0xc8, 0x7d, 0x5d,
                                       0x7e };
    g_autofree char *log = NULL;

    chr = console_setup(&f, "sn2-operator", &ring, &backend);
    start_log(&f);
    /* Ctrl-T, Ctrl-D leaves the mode, and the next byte is typed input. */
    qemu_chr_be_write(chr, (uint8_t *)"\x14\x04" "a", 3);
    g_assert_cmpmem(f.rx->data, f.rx->len, typed_a, sizeof(typed_a));
    g_byte_array_set_size(f.rx, 0);
    g_assert_cmpuint(shutdown_requests, ==, downs);
    /* Backspace edits the line; "pwr d" asks for the shutdown. */
    qemu_chr_be_write(chr, (uint8_t *)"\x14pwr x\x7f" "d\r", 9);
    g_assert_cmpuint(f.rx->len, ==, 0);
    g_assert_cmpuint(shutdown_requests, ==, downs + 1);
    /* Any other line is logged, and the console is typed into again. */
    qemu_chr_be_write(chr, (uint8_t *)"\x14" "help\r", 6);
    g_assert_cmpuint(shutdown_requests, ==, downs + 1);
    log = read_log(&f);
    expect_count(log, "operator command \"help\" is not modelled", 1);
    qemu_chr_be_write(chr, (uint8_t *)"a", 1);
    g_assert_cmpmem(f.rx->data, f.rx->len, typed_a, sizeof(typed_a));
    g_byte_array_set_size(f.rx, 0);
    g_remove(f.path);
    g_rmdir(f.dir);
    g_free(f.path);
    g_free(f.dir);
    g_byte_array_free(f.rx, true);
    qdev_unrealize(f.dev);
    qemu_chr_fe_deinit(&f.uart, false);
    object_unparent(OBJECT(f.dev));
    object_unparent(OBJECT(chr));
}

static void test_display(Fixture *f, gconstpointer data)
{
    static const uint8_t ack[] = { 0x7e, 0x25, 0, 0, 0, 0, 0, 0x68, 0x66,
                                   0x7e };
    static const uint8_t bad[] = { 0x25, 0xff, 0xff, 0xff, 0x9c, 0 };
    uint8_t args[32];
    unsigned n = put_string(args, "Prom starting...");

    /* The wire vector is fixed by hand, apart from the test encoder. */
    send_request(f, 5, 0x1005, 1, args, n);
    expect_wire(f, ack, sizeof(ack));
    send_request(f, 5, 0x1005, 0, NULL, 0);
    expect_reply(f, bad, sizeof(bad));
}

/* The kernel opens the event subchannel with the number it chose, 19. */
/* Reboot request: the reply, then a reset request; anything else is logged. */
static void test_reboot(Fixture *f, gconstpointer data)
{
    static const uint8_t ack[] = { 0x32, 0, 0, 0, 0, 0 };
    uint8_t p[40] = { 0x12, 0x0f, 0xff, 0xf0, 0x03, 0x00, 0x00, 1 };
    unsigned n = put_string(p + 8, "* rst");
    unsigned resets = reset_requests;
    g_autofree char *log = NULL;

    send_packet(f, p, 8 + n);
    expect_reply(f, ack, sizeof(ack));
    g_assert_cmpuint(reset_requests, ==, resets + 1);
    n = put_string(p + 8, "p 3 rst");
    send_packet(f, p, 8 + n);
    expect_reply(f, ack, sizeof(ack));
    g_assert_cmpuint(reset_requests, ==, resets + 2);
    /* The L2 probe before it fails: this machine has no L2. */
    {
        static const uint8_t no_l2[] = { 0x32, 0xff, 0xff, 0xff, 0xff, 0 };
        uint8_t q[40] = { 0x12, 0x1f, 0xff, 0xf0, 0x03, 0x00, 0x00, 1 };

        n = put_string(q + 8, "version");
        send_packet(f, q, 8 + n);
        expect_reply(f, no_l2, sizeof(no_l2));
        g_assert_cmpuint(reset_requests, ==, resets + 2);
    }
    /* An L2 probe that is not the "version" command has no known reply. */
    {
        uint8_t q[40] = { 0x12, 0x1f, 0xff, 0xf0, 0x03, 0x00, 0x00, 1 };

        n = put_string(q + 8, "status");
        send_packet(f, q, 8 + n);
    }
    /* An unknown command string has no known reply. */
    n = put_string(p + 8, "version");
    send_packet(f, p, 8 + n);
    g_assert_cmpuint(reset_requests, ==, resets + 2);
    log = read_log(f);
    expect_count(log, "unsupported request", 2);
}

/* Get time reads the RTC clock; set time is accepted and changes nothing. */
static void test_time(Fixture *f, gconstpointer data)
{
    static const uint8_t get[] = {
        0x25, 0, 0, 0, 0, 6,
        0, 0, 0, 0x07, 0xea, 0, 0, 0, 0, 11, 0, 0, 0, 0, 17,
        0, 0, 0, 0, 12, 0, 0, 0, 0, 34, 0, 0, 0, 0, 56,
    };
    static const uint8_t ok[] = { 0x25, 0, 0, 0, 0, 0 };
    uint8_t args[30];

    send_request(f, 5, 0x200e, 0, NULL, 0);
    expect_reply(f, get, sizeof(get));
    put_int(args, 2027);
    put_int(args + 5, 1);
    put_int(args + 10, 2);
    put_int(args + 15, 3);
    put_int(args + 20, 4);
    put_int(args + 25, 5);
    send_request(f, 5, 0x200d, 6, args, sizeof(args));
    expect_reply(f, ok, sizeof(ok));
    send_request(f, 5, 0x200e, 0, NULL, 0);
    expect_reply(f, get, sizeof(get));
}

static void test_event_subchannel(Fixture *f, gconstpointer data)
{
    static const uint8_t ack[] = { 0x7e, 0x25, 0, 0, 0, 0, 0, 0x68, 0x66,
                                   0x7e };
    static const uint8_t bad[] = { 0x25, 0xff, 0xff, 0xff, 0x9c, 0 };
    uint8_t args[5];

    put_int(args, 19);
    send_request(f, 5, 0x1007, 1, args, sizeof(args));
    expect_wire(f, ack, sizeof(ack));
    send_request(f, 5, 0x1007, 0, NULL, 0);
    expect_reply(f, bad, sizeof(bad));
}

/* A reply that cannot be queued is dropped and logged. */
static void test_reply_queue_full(Fixture *f, gconstpointer data)
{
    uint8_t args[5];
    unsigned n = put_int(args, 19);
    g_autofree char *log = NULL;

    set_room(f, 0);
    /* Each acknowledgement is ten bytes: 102 fit in the 1024-byte queue. */
    for (int i = 0; i < 103; i++) {
        send_request(f, 5, 0x1007, 1, args, n);
    }
    log = read_log(f);
    expect_count(log, "reply queue full", 1);
}

static void test_version_report_estimate(Fixture *f, gconstpointer data)
{
    static const uint8_t ack[] = { 0x7e, 0x25, 0, 0, 0, 0, 0, 0x68, 0x66,
                                   0x7e };
    uint8_t args[15];
    g_autofree char *log = NULL;

    /* The PROM's report: 1, then its version 5.04 as 5 and 4. */
    put_int(args, 1);
    put_int(args + 5, 5);
    put_int(args + 10, 4);
    send_request(f, 5, 0x100b, 3, args, sizeof(args));
    expect_wire(f, ack, sizeof(ack));
    /* The reply takes the request's index: another processor's slot. */
    send_request(f, 9, 0x100b, 3, args, sizeof(args));
    expect_reply(f, (const uint8_t[]){ 0x29, 0, 0, 0, 0, 0 }, 6);
    send_request(f, 5, 0x100b, 2, args, 10);
    expect_status(f, -100);
    log = read_log(f);
    expect_count(log, "answered by approximation", 2);
}

static void test_fifo_flow(Fixture *f, gconstpointer data)
{
    static const uint8_t ack[] = { 0x7e, 0x25, 0, 0, 0, 0, 0, 0x68, 0x66,
                                   0x7e };
    uint8_t args[32];
    unsigned n = put_string(args, "Init memory...");

    set_room(f, 4);
    send_request(f, 5, 0x1005, 1, args, n);
    g_assert_cmpuint(f->rx->len, ==, 4);
    set_room(f, 4);
    qemu_chr_fe_accept_input(&f->uart);
    g_assert_cmpuint(f->rx->len, ==, 8);
    set_room(f, 4096);
    qemu_chr_fe_accept_input(&f->uart);
    expect_wire(f, ack, sizeof(ack));
}

static void test_pending_reply_reset(Fixture *f, gconstpointer data)
{
    uint8_t args[32];
    unsigned n = put_string(args, "Init I/O...");

    set_room(f, 0);
    send_request(f, 5, 0x1005, 1, args, n);
    device_cold_reset(f->dev);
    set_room(f, 4096);
    qemu_chr_fe_accept_input(&f->uart);
    g_assert_cmpuint(f->rx->len, ==, 0);
}

static void test_plain_requests(Fixture *f, gconstpointer data)
{
    static const struct {
        uint16_t code;
        uint8_t reply[26];
        unsigned len;
    } cases[] = {
        { 0x0003, { 0x25, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x41, 0, 0, 0, 0, 'O' }, 16 },
        { 0x000e, { 0x25, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 }, 11 },
        { 0x0013, { 0x25, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'O' }, 16 },
        { 0x0009, { 0x25, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 }, 11 },
        { 0x0001, { 0x25, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 }, 11 },
        { 0x0015, { 0x25, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 }, 11 },
        { 0x0012, { 0x25, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0 }, 11 },
        { 0x0008, { 0x25, 0xff, 0xff, 0xff, 0x98, 0 }, 6 },
        /* One node, one processor, present and enabled. */
        { 0x0010, { 0x25, 0, 0, 0, 0, 4, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
                    0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, 26 },
    };
    uint8_t arg[5];
    g_autofree char *log = NULL;

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        send_request(f, 5, cases[i].code, 0, NULL, 0);
        expect_reply(f, cases[i].reply, cases[i].len);
    }
    /* The PROM sends no arguments; any other shape is not answered. */
    send_request(f, 5, 0x0003, 1, arg, put_int(arg, 1));
    log = read_log(f);
    expect_count(log, "unsupported request", 1);
}

/* The SH_SCRATCH2 word the machine loads: rack, bay, slab and partition. */
static void test_node_identity(void)
{
    g_assert_cmphex(sgi_l1_sn2_identity_word(1, 1, 0), ==, 0x0410006c);
    g_assert_cmphex(sgi_l1_sn2_identity_word(3, 2, 5), ==, 0x0c20056c);
}

/* The module and partition replies follow the properties. */
static void test_node_identity_placed(Fixture *f, gconstpointer data)
{
    static const uint8_t module[] = {
        0x25, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0xc2, 0, 0, 0, 0, 'O' };
    static const uint8_t partition[] = {
        0x25, 0, 0, 0, 0, 1, 0, 0, 0, 0, 5 };

    send_request(f, 5, 0x0003, 0, NULL, 0);
    expect_reply(f, module, sizeof(module));
    send_request(f, 5, 0x0009, 0, NULL, 0);
    expect_reply(f, partition, sizeof(partition));
}

/* Two processors: the presence and enable words have slices 0 and 2 set. */
static void test_two_cpus(Fixture *f, gconstpointer data)
{
    static const uint8_t presence[] = {
        0x25, 0, 0, 0, 0, 4, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2,
        0, 0, 0, 0, 5, 0, 0, 0, 0, 5 };

    send_request(f, 5, 0x0010, 0, NULL, 0);
    expect_reply(f, presence, sizeof(presence));
}

/* The datasheet's Table 21, bytes 0 to 71, for the 512 MB module. */
static const uint8_t spd[72] = {
        0x80, 0x08, 0x07, 0x0d, 0x0b, 0x01, 0x48, 0x00,
        0x04, 0x50, 0x70, 0x02, 0x82, 0x08, 0x08, 0x01,
        0x0e, 0x04, 0x1c, 0x01, 0x02, 0x20, 0xc0, 0x60,
        0x70, 0x75, 0x75, 0x3c, 0x28, 0x3c, 0x28, 0x80,
        0x60, 0x60, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x37, 0x46, 0x30, 0x28, 0x50, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0xd3,
        0x2c, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

/* The Altix 4700's DDR2-style record: bytes 2, 5, 18, 23, 25, 42, 63 differ. */
static const uint8_t spd_ddr2[72] = {
        0x80, 0x08, 0x08, 0x0d, 0x0b, 0x60, 0x48, 0x00,
        0x04, 0x50, 0x70, 0x02, 0x82, 0x08, 0x08, 0x01,
        0x0e, 0x04, 0x18, 0x01, 0x02, 0x20, 0xc0, 0x50,
        0x70, 0x00, 0x75, 0x3c, 0x28, 0x3c, 0x28, 0x80,
        0x60, 0x60, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x37, 0x69, 0x30, 0x28, 0x50, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0xcd,
        0x2c, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

static void send_eeprom(Fixture *f, uint32_t id, uint32_t selector,
                        uint32_t offset, uint32_t length)
{
    uint8_t args[20];

    put_int(args, id);
    put_int(args + 5, selector);
    put_int(args + 10, offset);
    put_int(args + 15, length);
    send_request(f, 5, 0x0006, 4, args, sizeof(args));
}

/* A status-0 reply: bytes left, then @table's bytes from offset. */
static void expect_spd_of(Fixture *f, const uint8_t *table, uint32_t offset,
                          uint32_t length, uint32_t left)
{
    uint8_t reply[6 + 5 + 1 + 64] = { 0x25, 0, 0, 0, 0, length ? 2 : 1, 0 };
    unsigned n = 12;

    stl_be_p(reply + 7, left);
    if (length) {
        reply[11] = 0x80 | length;
        for (unsigned i = 0; i < length; i++) {
            reply[n++] = offset + i < sizeof(spd) ? table[offset + i] : 0;
        }
    } else {
        n = 11;
    }
    expect_reply(f, reply, n);
}

static void expect_spd(Fixture *f, uint32_t offset, uint32_t length,
                       uint32_t left)
{
    expect_spd_of(f, spd, offset, length, left);
}

static void test_spd(Fixture *f, gconstpointer data)
{
    /* The PROM's order: bank-major, slot ascending. */
    static const uint8_t ids[] = { 8, 16, 9, 17, 10, 18, 11, 19,
                                   12, 20, 13, 21, 14, 22, 15, 23 };
    uint8_t sum = 0;

    /* The L1 refuses a record whose byte 63 is not the sum of 0 to 62. */
    for (unsigned i = 0; i < 63; i++) {
        sum += spd[i];
    }
    g_assert_cmpuint(sum, ==, spd[63]);
    /* The checksum byte on the wire, so the device's copy is checked too. */
    send_eeprom(f, 8, 4, 56, 8);
    expect_spd(f, 56, 8, 192);
    for (unsigned i = 0; i < sizeof(ids); i++) {
        send_eeprom(f, ids[i], 4, 0, 48);
        if (i < 4) {
            expect_spd(f, 0, 48, 208);
        } else {
            expect_status(f, -104);
        }
    }
}

static void test_eeprom_ranges(Fixture *f, gconstpointer data)
{
    send_eeprom(f, 8, 4, 40, 16);
    expect_spd(f, 40, 16, 200);
    /* A read past the end is cut and leaves nothing. */
    send_eeprom(f, 8, 4, 250, 16);
    expect_spd(f, 250, 6, 0);
    send_eeprom(f, 8, 4, 64, 64);
    expect_spd(f, 64, 64, 128);
    /* Length 0 sends the count and no data. */
    send_eeprom(f, 8, 4, 0, 0);
    expect_spd(f, 0, 0, 256);
    send_eeprom(f, 8, 4, 256, 1);
    expect_status(f, -105);
    send_eeprom(f, 8, 5, 0, 48);
    expect_status(f, -105);
    send_eeprom(f, 8, 0, 0, 48);
    expect_status(f, -104);
    /* An empty slot is -104 whatever the selector. */
    send_eeprom(f, 10, 5, 0, 48);
    expect_status(f, -104);
}

/* The node's board area, from its own first byte; the PROM sums it to 0. */
static const uint8_t board_area[] = {
    0x01, 0x03, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xc0,
    0xc0, 0xc0, 0xc0, 0xc0, 0xc1, 0x00, 0xc0, 0xc1,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3a,
};

static const uint8_t chassis_area[] = {
    0x01, 0x01, 0x00, 0xc0, 0xc0, 0xc1, 0x00, 0xbd,
};

static void expect_area_of(Fixture *f, const uint8_t *area, unsigned size,
                           uint32_t offset, uint32_t length)
{
    uint8_t reply[6 + 5 + 1 + 64] = { 0x25, 0, 0, 0, 0, 2, 0 };
    uint32_t end = MIN(offset + length, size);

    stl_be_p(reply + 7, size - end);
    reply[11] = 0x80 | (end - offset);
    memcpy(reply + 12, area + offset, end - offset);
    expect_reply(f, reply, 12 + end - offset);
}

static void expect_board_area(Fixture *f, uint32_t offset, uint32_t length)
{
    expect_area_of(f, board_area, sizeof(board_area), offset, length);
}

/* As the PROM checks an area: byte 1 counts 8-byte units that sum to 0. */
static void check_area(const uint8_t *area, unsigned size)
{
    uint8_t sum = 0;

    g_assert_cmpuint(area[1] * 8, ==, size);
    for (unsigned i = 0; i < size; i++) {
        sum += area[i];
    }
    g_assert_cmpuint(sum, ==, 0);
}

static void test_board_area(Fixture *f, gconstpointer data)
{
    g_autofree char *log = NULL;

    check_area(board_area, sizeof(board_area));
    check_area(chassis_area, sizeof(chassis_area));

    send_eeprom(f, 1, 2, 0, 64);
    expect_board_area(f, 0, 64);
    send_eeprom(f, 1, 2, 8, 8);
    expect_board_area(f, 8, 8);
    send_eeprom(f, 1, 2, 20, 64);
    expect_board_area(f, 20, 64);
    send_eeprom(f, 1, 2, sizeof(board_area), 64);
    expect_status(f, -105);
    /* No riser is fitted, so the I/O brick's record is absent. */
    send_eeprom(f, 98, 2, 0, 64);
    expect_status(f, -104);
    send_eeprom(f, 1, 1, 0, 64);
    expect_area_of(f, chassis_area, sizeof(chassis_area), 0, 64);
    send_eeprom(f, 1, 1, sizeof(chassis_area), 64);
    expect_status(f, -105);
    /* Other selectors have no known contents. */
    send_eeprom(f, 98, 1, 0, 64);
    log = read_log(f);
    expect_count(log, "unsupported request", 1);
}

/* A bad cpu count fails to realize, and an unrealized controller frees its link. */
static void test_realize_failures(void)
{
    DeviceState *first = qdev_new(TYPE_SGI_L1_SN2);
    DeviceState *dev = qdev_new(TYPE_SGI_L1_SN2);
    g_autofree char *label = NULL;
    Error *err = NULL;

    qdev_prop_set_uint32(dev, "cpus", 3);
    g_assert_false(qdev_realize(dev, NULL, &err));
    g_assert_nonnull(err);
    error_free(err);
    object_unref(OBJECT(dev));

    qdev_realize(first, NULL, &error_abort);
    label = g_strdup(sgi_l1_sn2_link(SGI_L1_SN2(first))->label);
    g_assert_nonnull(qemu_chr_find(label));
    qdev_unrealize(first);
    object_unparent(OBJECT(first));
    object_unref(OBJECT(first));
    g_assert_null(qemu_chr_find(label));
}

static void test_reset(Fixture *f, gconstpointer data)
{
    g_autofree char *log = NULL;

    send_bytes(f, typed, 13); /* between escape and escaped byte */
    device_cold_reset(f->dev);
    send_bytes(f, typed + 13, sizeof(typed) - 13);
    send_bytes(f, identity, sizeof(identity));
    log = read_log(f);
    expect_count(log, "unsupported request", 0);
    expect_identity_reply(f);
    expect_count(log, "invalid", 0);
}

static void test_migration(Fixture *f, gconstpointer data)
{
    const VMStateDescription *vmsd = DEVICE_GET_CLASS(f->dev)->vmsd;
    QIOChannelBuffer *buffer = qio_channel_buffer_new(1024);
    QEMUFile *file = qemu_file_new_output(QIO_CHANNEL(buffer));
    g_autoptr(GByteArray) saved = g_byte_array_new();
    g_autofree char *log = NULL;
    unsigned split = GPOINTER_TO_UINT(data);

    send_bytes(f, typed, split);
    g_assert_cmpint(vmstate_save_state(file, vmsd, f->dev, NULL,
                                       &error_abort), ==, 0);
    g_assert_cmpint(qemu_fflush(file), ==, 0);
    g_byte_array_append(saved, buffer->data, buffer->usage);
    g_byte_array_append(saved, (const uint8_t *)"", 1);
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
    device_cold_reset(f->dev);
    buffer = qio_channel_buffer_new(saved->len);
    memcpy(buffer->data, saved->data, saved->len);
    buffer->usage = saved->len;
    file = qemu_file_new_input(QIO_CHANNEL(buffer));
    g_assert_cmpint(vmstate_load_state(file, vmsd, f->dev, vmsd->version_id,
                                       &error_abort), ==, 0);
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
    send_bytes(f, typed + split, sizeof(typed) - split);
    log = read_log(f);
    expect_count(log, "unsupported request", 0);
    expect_typed_reply(f);
    expect_count(log, "invalid", 0);
}

static GByteArray *migrate_save(Fixture *f)
{
    const VMStateDescription *vmsd = DEVICE_GET_CLASS(f->dev)->vmsd;
    QIOChannelBuffer *buffer = qio_channel_buffer_new(2048);
    QEMUFile *file = qemu_file_new_output(QIO_CHANNEL(buffer));
    GByteArray *saved = g_byte_array_new();

    g_assert_cmpint(vmstate_save_state(file, vmsd, f->dev, NULL,
                                       &error_abort), ==, 0);
    g_assert_cmpint(qemu_fflush(file), ==, 0);
    g_byte_array_append(saved, buffer->data, buffer->usage);
    g_byte_array_append(saved, (const uint8_t *)"", 1);
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
    return saved;
}

static void migrate_load(Fixture *f, GByteArray *saved)
{
    const VMStateDescription *vmsd = DEVICE_GET_CLASS(f->dev)->vmsd;
    QIOChannelBuffer *buffer = qio_channel_buffer_new(saved->len);
    QEMUFile *file;

    memcpy(buffer->data, saved->data, saved->len);
    buffer->usage = saved->len;
    file = qemu_file_new_input(QIO_CHANNEL(buffer));
    g_assert_cmpint(vmstate_load_state(file, vmsd, f->dev, vmsd->version_id,
                                       &error_abort), ==, 0);
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
}

/* Save the device's state, reset it and load the state back. */
static void migrate(Fixture *f)
{
    g_autoptr(GByteArray) saved = migrate_save(f);

    device_cold_reset(f->dev);
    migrate_load(f, saved);
}

/* The operator's escape (Ctrl-T) leaves the console in a mode a stream keeps. */
static void test_migration_in_operator_mode(void)
{
    ChardevRingbuf ring = { .has_size = true, .size = 64 };
    ChardevBackend backend = { .type = CHARDEV_BACKEND_KIND_RINGBUF };
    Chardev *chr;
    Fixture f = { .room = 4096 };
    unsigned downs = shutdown_requests;

    chr = console_setup(&f, "sn2-operator-migrate", &ring, &backend);
    qemu_chr_be_write(chr, (uint8_t *)"\x14", 1);
    migrate(&f);
    /* The mode survived: the next line is an operator command. */
    qemu_chr_be_write(chr, (uint8_t *)"pwr d\r", 6);
    g_assert_cmpuint(shutdown_requests, ==, downs + 1);
    g_byte_array_free(f.rx, true);
    qdev_unrealize(f.dev);
    qemu_chr_fe_deinit(&f.uart, false);
    object_unparent(OBJECT(f.dev));
    object_unparent(OBJECT(chr));
}

/* A full frame in flight: the class byte, 127 text bytes and two checks. */
static void test_migration_full_frame(Fixture *f, gconstpointer data)
{
    uint8_t frame[1 + 130];

    frame[0] = 0x7e;
    memset(frame + 1, 0x41, 130);
    send_bytes(f, frame, sizeof(frame));
    migrate(f);
}

static void test_pending_reply_migration(Fixture *f, gconstpointer data)
{
    static const uint8_t ack[] = { 0x7e, 0x25, 0, 0, 0, 0, 0, 0x68, 0x66,
                                   0x7e };
    const VMStateDescription *vmsd = DEVICE_GET_CLASS(f->dev)->vmsd;
    QIOChannelBuffer *buffer = qio_channel_buffer_new(2048);
    QEMUFile *file = qemu_file_new_output(QIO_CHANNEL(buffer));
    g_autoptr(GByteArray) saved = g_byte_array_new();
    uint8_t args[32];
    unsigned n = put_string(args, "Running");

    set_room(f, 0);
    send_request(f, 5, 0x1005, 1, args, n);
    g_assert_cmpint(vmstate_save_state(file, vmsd, f->dev, NULL,
                                       &error_abort), ==, 0);
    g_assert_cmpint(qemu_fflush(file), ==, 0);
    g_byte_array_append(saved, buffer->data, buffer->usage);
    g_byte_array_append(saved, (const uint8_t *)"", 1);
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
    device_cold_reset(f->dev);
    buffer = qio_channel_buffer_new(saved->len);
    memcpy(buffer->data, saved->data, saved->len);
    buffer->usage = saved->len;
    file = qemu_file_new_input(QIO_CHANNEL(buffer));
    g_assert_cmpint(vmstate_load_state(file, vmsd, f->dev, vmsd->version_id,
                                       &error_abort), ==, 0);
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
    set_room(f, 4096);
    qemu_chr_fe_accept_input(&f->uart);
    expect_wire(f, ack, sizeof(ack));
}

/* A brick of up to four links: each is a Fixture view of one device. */
typedef struct BrickConfig {
    uint32_t links;
    uint32_t routers;
    uint32_t type;
    uint32_t cpus[4];
    bool dimms[4];
    bool console;
    uint32_t io_type;
    /* Leave every per-link property at its default. */
    bool defaults;
} BrickConfig;

typedef struct Brick {
    Fixture link[4];
    Fixture router[2];
    BrickConfig config;
} Brick;

static const BrickConfig cbrick = {
    .links = 2, .type = 0x35, .cpus = { 2, 1 }, .dimms = { true, true },
    .console = true,
};
/* The second node has no DIMM and no processor: a remote stand-in. */
static const BrickConfig stand_in = {
    .links = 2, .type = 0x35, .cpus = { 1, 0 }, .dimms = { true, false },
};
/* Four nodes: two processors, one, one and none; the third has no DIMM. */
static const BrickConfig crbrick = {
    .links = 4, .type = 0x40, .cpus = { 2, 1, 1, 0 },
    .dimms = { true, true, false, true }, .console = true,
};
/* A CR-brick: four nodes and the two routers' channels. */
static const BrickConfig crbrick_routers = {
    .links = 4, .routers = 2, .type = 0x40, .cpus = { 1, 1, 1, 1 },
    .dimms = { true, true, true, true },
};
/* A C-brick with an IX-brick attached: type 4 answers '=', not '5'. */
static const BrickConfig io_brick = {
    .links = 4, .type = 0x35, .io_type = 0x3d, .cpus = { 1, 1, 1, 1 },
    .dimms = { true, true, true, true },
};
static const BrickConfig default_links = {
    .links = 4, .type = 0x40, .defaults = true,
};
static const BrickConfig three_links = {
    .links = 3, .type = 0x40, .cpus = { 1, 1, 1 },
    .dimms = { true, true, true },
};
/* A router's L1: one link, no processor, read through a mailbox. */
static const BrickConfig mailbox = {
    .links = 1, .type = 'O', .cpus = { 0, 1 }, .dimms = { true, true },
};

/* A one-link brick per slot letter an XG2N TIO's PROM set-up may see. */
static const BrickConfig slot_letters[] = {
    { .links = 1, .type = 'l', .cpus = { 1, 0 }, .dimms = { true, true } },
    { .links = 1, .type = '^', .cpus = { 1, 0 }, .dimms = { true, true } },
    { .links = 1, .type = 'b', .cpus = { 1, 0 }, .dimms = { true, true } },
    { .links = 1, .type = 'o', .cpus = { 1, 0 }, .dimms = { true, true } },
    { .links = 1, .type = 'D', .cpus = { 0, 0 }, .dimms = { false } },
};

/* A brick letter and the DIMM record its L1 serves. */
typedef struct SpdCase {
    BrickConfig config;
    const char *name;
    const uint8_t *table;
} SpdCase;

#define SPD_CASE(letter, label, record) \
    { .config = { .links = 1, .type = letter, .cpus = { 1 }, \
                  .dimms = { true } }, .name = label, .table = record }
static const SpdCase spd_cases[] = {
    SPD_CASE('c', "c", spd_ddr2),
    SPD_CASE('O', "O", spd),
    SPD_CASE(0x35, "0x35", spd),
    SPD_CASE(0x3d, "0x3d", spd),
    SPD_CASE('M', "M", spd),
    SPD_CASE('l', "l", spd),
    SPD_CASE('^', "caret", spd),
    SPD_CASE('b', "b", spd),
};

static void setup_brick(Brick *b, gconstpointer data)
{
    const BrickConfig *c = data;
    DeviceState *dev = qdev_new(TYPE_SGI_L1_SN2);

    b->config = *c;
    qdev_prop_set_uint32(dev, "links", c->links);
    qdev_prop_set_uint32(dev, "router-links", c->routers);
    qdev_prop_set_uint32(dev, "brick-type", c->type);
    qdev_prop_set_uint32(dev, "io-brick-type", c->io_type);
    if (!c->defaults) {
        qdev_prop_set_uint32(dev, "cpus", c->cpus[0]);
        qdev_prop_set_uint32(dev, "link1-cpus", c->cpus[1]);
        qdev_prop_set_bit(dev, "dimms", c->dimms[0]);
        qdev_prop_set_bit(dev, "link1-dimms", c->dimms[1]);
        qdev_prop_set_uint32(dev, "link2-cpus", c->cpus[2]);
        qdev_prop_set_uint32(dev, "link3-cpus", c->cpus[3]);
        qdev_prop_set_bit(dev, "link2-dimms", c->dimms[2]);
        qdev_prop_set_bit(dev, "link3-dimms", c->dimms[3]);
    }
    if (c->console) {
        ChardevRingbuf ring = { .has_size = true, .size = 256 };
        ChardevBackend backend = { .type = CHARDEV_BACKEND_KIND_RINGBUF };

        backend.u.ringbuf.data = &ring;
        qdev_prop_set_chr(dev, "chardev",
                          qemu_chardev_new("brick-console",
                                           TYPE_CHARDEV_RINGBUF, &backend,
                                           NULL, &error_abort));
    }
    qdev_realize(dev, NULL, &error_abort);
    device_cold_reset(dev);
    for (unsigned i = 0; i < c->links; i++) {
        Fixture *f = &b->link[i];

        f->rx = g_byte_array_new();
        f->room = 4096;
        f->dev = dev;
        qemu_chr_fe_init(&f->uart, sgi_l1_sn2_link_at(SGI_L1_SN2(dev), i),
                         &error_abort);
        qemu_chr_fe_set_handlers(&f->uart, can_read, receive, NULL, NULL,
                                 f, NULL, true);
    }
    for (unsigned i = 0; i < c->routers; i++) {
        Fixture *f = &b->router[i];

        f->rx = g_byte_array_new();
        f->room = 4096;
        f->dev = dev;
        qemu_chr_fe_init(&f->uart, sgi_l1_sn2_router_link(SGI_L1_SN2(dev), i),
                         &error_abort);
        qemu_chr_fe_set_handlers(&f->uart, can_read, receive, NULL, NULL,
                                 f, NULL, true);
    }
    start_log(&b->link[0]);
}

static void teardown_brick(Brick *b, gconstpointer data)
{
    DeviceState *dev = b->link[0].dev;
    Chardev *console = qemu_chr_find("brick-console");

    qemu_set_log_filename_flags(NULL, 0, &error_abort);
    drain_call_rcu();
    for (unsigned i = 0; i < b->config.links; i++) {
        /* Every reply must have been checked by its test. */
        g_assert_cmpuint(b->link[i].rx->len, ==, 0);
        g_byte_array_free(b->link[i].rx, true);
    }
    for (unsigned i = 0; i < b->config.routers; i++) {
        g_assert_cmpuint(b->router[i].rx->len, ==, 0);
        g_byte_array_free(b->router[i].rx, true);
    }
    qdev_unrealize(dev);
    for (unsigned i = 0; i < b->config.links; i++) {
        qemu_chr_fe_deinit(&b->link[i].uart, false);
    }
    for (unsigned i = 0; i < b->config.routers; i++) {
        qemu_chr_fe_deinit(&b->router[i].uart, false);
    }
    object_unparent(OBJECT(dev));
    object_unref(OBJECT(dev));
    if (console) {
        object_unparent(OBJECT(console));
    }
    g_remove(b->link[0].path);
    g_rmdir(b->link[0].dir);
    g_free(b->link[0].path);
    g_free(b->link[0].dir);
}

static void expect_ints_at(Fixture *f, uint8_t index, unsigned count,
                           const uint32_t *value)
{
    uint8_t reply[6 + 5 * 10] = { 0x20 | index, 0, 0, 0, 0, count };

    for (unsigned i = 0; i < count; i++) {
        put_int(reply + 6 + 5 * i, value[i]);
    }
    expect_reply(f, reply, 6 + 5 * count);
}

static void expect_ints(Fixture *f, unsigned count, const uint32_t *value)
{
    expect_ints_at(f, 5, count, value);
}

/* The same bytes on both links: only the slab differs. */
static void test_link_identity(Brick *b, gconstpointer data)
{
    /* The all-slab reply: nodes, processors, then presence and enable. */
    const uint32_t presence[] = { 2, 3, 5, 5, 1, 1 };
    const uint32_t module[] = { (1 << 6) | 1, 0x35 };
    const uint32_t slot[] = { 0, 0x35 };

    for (unsigned link = 0; link < 2; link++) {
        Fixture *f = &b->link[link];
        const uint32_t slab = link;

        send_request(f, 5, 0x000e, 0, NULL, 0);
        expect_ints(f, 1, &slab);
        send_request(f, 5, 0x0003, 0, NULL, 0);
        expect_ints(f, 2, module);
        send_request(f, 5, 0x0013, 0, NULL, 0);
        expect_ints(f, 2, slot);
        send_request(f, 5, 0x0010, 0, NULL, 0);
        expect_ints(f, 6, presence);
    }
}

/* The slot type is the configured letter, and no letter alters the module. */
static void test_slot_letter(Brick *b, gconstpointer data)
{
    const uint32_t module[] = { (1 << 6) | 1, b->config.type };
    const uint32_t slot[] = { 0, b->config.type };

    send_request(&b->link[0], 5, 0x0013, 0, NULL, 0);
    expect_ints(&b->link[0], 2, slot);
    send_request(&b->link[0], 5, 0x0003, 0, NULL, 0);
    expect_ints(&b->link[0], 2, module);
}

/* The PROM asks all 16 DIMM slots of a node, bank-major. */
static void test_link_spd(Brick *b, gconstpointer data)
{
    static const uint8_t ids[] = { 8, 16, 9, 17, 10, 18, 11, 19,
                                   12, 20, 13, 21, 14, 22, 15, 23 };
    Fixture *with = &b->link[0], *without = &b->link[1];

    for (unsigned i = 0; i < sizeof(ids); i++) {
        send_eeprom(without, ids[i], 4, 0, 48);
        expect_status(without, -104);
        send_eeprom(with, ids[i], 4, 0, 48);
        if (i < 4) {
            expect_spd(with, 0, 48, 208);
        } else {
            expect_status(with, -104);
        }
    }
    /* The checksum byte of a populated link, as the L1 checks it. */
    send_eeprom(with, 8, 4, 56, 8);
    expect_spd(with, 56, 8, 192);
}

/* Only brick type 'c' serves the DDR2-style record; the rest keep the DDR1. */
static void test_brick_spd(Brick *b, gconstpointer data)
{
    const SpdCase *c = data;
    uint8_t sum = 0;

    for (unsigned i = 0; i < 63; i++) {
        sum += c->table[i];
    }
    g_assert_cmpuint(sum, ==, c->table[63]);
    send_eeprom(&b->link[0], 8, 4, 0, 64);
    expect_spd_of(&b->link[0], c->table, 0, 64, 192);
    send_eeprom(&b->link[0], 17, 4, 64, 8);
    expect_spd_of(&b->link[0], c->table, 64, 8, 184);
}

/* The two tables differ in exactly the bytes the page lists. */
static void test_spd_ddr2_delta(void)
{
    static const unsigned changed[] = { 2, 5, 18, 23, 25, 42, 63 };
    unsigned n = 0;

    for (unsigned i = 0; i < sizeof(spd); i++) {
        if (spd[i] != spd_ddr2[i]) {
            g_assert_cmpuint(n, <, ARRAY_SIZE(changed));
            g_assert_cmpuint(i, ==, changed[n++]);
        }
    }
    g_assert_cmpuint(n, ==, ARRAY_SIZE(changed));
}

/* A processor-less link of an L1 with processors answers 0x100b (estimate). */
static void test_version_processorless(Brick *b, gconstpointer data)
{
    static const uint8_t ack[] = { 0x7e, 0x25, 0, 0, 0, 0, 0, 0x68, 0x66,
                                   0x7e };
    uint8_t args[15];
    g_autofree char *log = NULL;

    put_int(args, 1);
    put_int(args + 5, 5);
    put_int(args + 10, 4);
    send_request(&b->link[1], 5, 0x100b, 3, args, sizeof(args));
    expect_wire(&b->link[1], ack, sizeof(ack));
    send_request(&b->link[0], 5, 0x100b, 3, args, sizeof(args));
    expect_wire(&b->link[0], ack, sizeof(ack));
    send_request(&b->link[1], 5, 0x100b, 2, args, 10);
    expect_status(&b->link[1], -100);
    send_request(&b->link[0], 5, 0x100b, 2, args, 10);
    expect_status(&b->link[0], -100);
    /* Any other request stays refused on the link with no processor. */
    send_request(&b->link[1], 5, 0x0042, 0, NULL, 0);
    log = read_log(&b->link[0]);
    expect_count(log, "answered by approximation", 2);
    expect_count(log, "not answered", 0);
    expect_count(log, "unsupported request link=1", 1);
}

/* A router's L1 has no processor on any link and keeps staying silent. */
static void test_version_router(Brick *b, gconstpointer data)
{
    uint8_t args[15];
    g_autofree char *log = NULL;

    put_int(args, 1);
    put_int(args + 5, 5);
    put_int(args + 10, 4);
    /* The mailbox config's link1-cpus of 1 is past its one link: no count. */
    send_request(&b->link[0], 5, 0x100b, 3, args, sizeof(args));
    log = read_log(&b->link[0]);
    expect_count(log, "link 0 request 0x100b not answered", 1);
    expect_count(log, "answered by approximation", 0);
}

/* The PROM's L2 probe, sent on index 0x12: the text goes to 0x1ffff003. */
static void send_l2_probe(Fixture *f, const char *text)
{
    uint8_t p[40] = { 0x12, 0x1f, 0xff, 0xf0, 0x03, 0x00, 0x00, 1 };

    send_packet(f, p, 8 + put_string(p + 8, text));
}

/* No L2: "version" is answered on its own link, never silently. */
static void test_l2_probe(Brick *b, gconstpointer data)
{
    static const uint8_t no_l2[] = { 0x32, 0xff, 0xff, 0xff, 0xff, 0 };
    unsigned links = b->config.links;
    g_autofree char *log = NULL;

    for (unsigned link = 0; link < links; link++) {
        send_l2_probe(&b->link[link], "version");
        expect_reply(&b->link[link], no_l2, sizeof(no_l2));
        for (unsigned other = 0; other < links; other++) {
            g_assert_cmpuint(b->link[other].rx->len, ==, 0);
        }
    }
    /* Any other text has no known reply: logged, nothing sent. */
    for (unsigned link = 0; link < links; link++) {
        send_l2_probe(&b->link[link], "status");
        g_assert_cmpuint(b->link[link].rx->len, ==, 0);
    }
    log = read_log(&b->link[0]);
    for (unsigned link = 0; link < links; link++) {
        g_autofree char *line = g_strdup_printf("unsupported request link=%u "
                                                "index=18 address=0x1ffff003",
                                                link);

        expect_count(log, line, 1);
    }
}

/* After the second node's memory set-up the PROM asks on request slot 9. */
static void test_remote_requests(Brick *b, gconstpointer data)
{
    const uint32_t module[] = { (1 << 6) | 1, 0x35 };
    /* Slab 1 has no processor: its presence and enable words are 0. */
    const uint32_t presence[] = { 2, 1, 1, 1, 0, 0 };
    uint8_t not_string[] = { 0x29, 0xff, 0xff, 0xff, 0x9a, 0 };
    Fixture *f = &b->link[1];
    uint8_t args[32];
    unsigned n = put_string(args, "Memory test");

    send_request(f, 9, 0x1005, 1, args, n);
    expect_reply(f, (const uint8_t[]){ 0x29, 0, 0, 0, 0, 0 }, 6);
    /* The display handler wants a string. */
    send_request(f, 9, 0x1005, 1, args, put_int(args, 1));
    expect_reply(f, not_string, sizeof(not_string));
    send_eeprom(f, 1, 2, 0, 64);
    expect_board_area(f, 0, 64);
    send_request(f, 9, 0x0003, 0, NULL, 0);
    expect_ints_at(f, 9, 2, module);
    send_request(f, 9, 0x0010, 0, NULL, 0);
    expect_ints_at(f, 9, 6, presence);
}

/* Anything the L1 section does not list is refused, never answered. */
static void test_unlisted_refused(Brick *b, gconstpointer data)
{
    g_autofree char *log = NULL;

    send_request(&b->link[1], 5, 0x0042, 0, NULL, 0);
    send_request(&b->link[0], 5, 0x0042, 0, NULL, 0);
    log = read_log(&b->link[0]);
    expect_count(log, "unsupported request link=1", 1);
    expect_count(log, "unsupported request link=0", 1);
}

static void console_write(const char *keys)
{
    qemu_chr_be_write(qemu_chr_find("brick-console"), (const uint8_t *)keys,
                      strlen(keys));
}

static char *console_text(void)
{
    return qmp_ringbuf_read("brick-console", 64, false, 0, &error_abort);
}

/* Class 2 text with the console index in the header, as the PROM sends it. */
static void node_prints(Brick *b, unsigned link, uint8_t index,
                        const char *text)
{
    uint8_t p[32] = { 0x40 | index };

    memcpy(p + 1, text, strlen(text));
    send_packet(&b->link[link], p, 1 + strlen(text));
}

/* The frame a typed key becomes: the console index, then the byte. */
static void expect_key(Fixture *f, uint8_t index)
{
    const uint8_t key[] = { index, 'k' };

    expect_reply(f, key, sizeof(key));
}

static void test_console_routing(Brick *b, gconstpointer data)
{
    g_autofree char *text = NULL;

    /* The L1 starts at its prompt: output is dropped, keys are not typed. */
    node_prints(b, 0, 4, "lost");
    console_write("k");
    g_free(console_text());
    g_assert_cmpuint(b->link[0].rx->len, ==, 0);
    /* Ctrl-D enters console mode and output arrives in arrival order. */
    console_write("\x04");
    node_prints(b, 0, 4, "A>");
    node_prints(b, 1, 4, "B>");
    text = console_text();
    g_assert_cmpstr(text, ==, "A>B>");
    /* Both print at index 4, slab 1 last: keys still go to slab 0. */
    console_write("k");
    expect_key(&b->link[0], 4);
    g_assert_cmpuint(b->link[1].rx->len, ==, 0);
    /* Slab 0 leaves index 4, so the lowest slab at index 4 is slab 1. */
    node_prints(b, 0, 5, ".");
    console_write("k");
    expect_key(&b->link[1], 4);
    /* With nobody at index 4 the keys follow the last sender. */
    node_prints(b, 1, 6, ".");
    console_write("k");
    expect_key(&b->link[1], 6);
    node_prints(b, 0, 5, ".");
    console_write("k");
    expect_key(&b->link[0], 5);
    /* Ctrl-T returns to the prompt: output is dropped again. */
    g_free(console_text());
    console_write("\x14");
    node_prints(b, 1, 6, "dropped");
    g_free(text);
    text = console_text();
    g_assert_cmpstr(text, ==, "");
    console_write("k");
    g_assert_cmpuint(b->link[1].rx->len, ==, 0);
}

/* A frame dropped at the prompt still moves the target: slab 1 is at 4. */
static void test_console_retarget_dropped(Brick *b, gconstpointer data)
{
    node_prints(b, 1, 4, "dropped");
    console_write("\x04k");
    expect_key(&b->link[1], 4);
    g_assert_cmpuint(b->link[0].rx->len, ==, 0);
}

/* A reset puts the L1 back at its prompt with the target on slab 0. */
static void test_console_reset(Brick *b, gconstpointer data)
{
    console_write("\x04");
    node_prints(b, 1, 6, ".");
    g_free(console_text());
    device_cold_reset(b->link[0].dev);
    console_write("k");
    g_assert_cmpuint(b->link[0].rx->len + b->link[1].rx->len, ==, 0);
    console_write("\x04k");
    expect_key(&b->link[0], 0);
}

static void test_brick_migration(Brick *b, gconstpointer data)
{
    static const uint8_t reply[] = { 0x22, 0, 0, 0, 0, 2,
                                     0, 0, 0, 0, 0x41, 0, 0, 0, 0, 0x35 };
    g_autofree char *text = NULL;

    console_write("\x04");
    node_prints(b, 1, 6, "y");
    /* Half a request in flight on slab 1 when the state is saved. */
    send_bytes(&b->link[1], identity, 6);
    migrate(&b->link[0]);
    send_bytes(&b->link[1], identity + 6, sizeof(identity) - 6);
    expect_reply(&b->link[1], reply, sizeof(reply));
    text = console_text();
    g_assert_cmpstr(text, ==, "y");
    /* The console mode and the target came back too. */
    console_write("k");
    expect_key(&b->link[1], 6);
}

/* A reply queued for link 1 survives a save and load, link 0's stays empty. */
static void test_brick_queued_reply(Brick *b, gconstpointer data)
{
    const uint32_t slab = 1;
    Fixture *f = &b->link[1];

    set_room(f, 0);
    send_request(f, 5, 0x000e, 0, NULL, 0);
    migrate(&b->link[0]);
    set_room(f, 4096);
    qemu_chr_fe_accept_input(&f->uart);
    expect_ints(f, 1, &slab);
}

/* A subsection is sent only by a brick with the links it carries. */
static bool stream_has(Fixture *f, const char *name)
{
    const VMStateDescription *vmsd = DEVICE_GET_CLASS(f->dev)->vmsd;
    QIOChannelBuffer *buffer = qio_channel_buffer_new(2048);
    QEMUFile *file = qemu_file_new_output(QIO_CHANNEL(buffer));
    bool found = false;

    g_assert_cmpint(vmstate_save_state(file, vmsd, f->dev, NULL,
                                       &error_abort), ==, 0);
    g_assert_cmpint(qemu_fflush(file), ==, 0);
    for (size_t i = 0; i + strlen(name) <= buffer->usage; i++) {
        found |= !memcmp(buffer->data + i, name, strlen(name));
    }
    qemu_fclose(file);
    object_unref(OBJECT(buffer));
    return found;
}

static void test_one_link_stream(Fixture *f, gconstpointer data)
{
    g_assert_false(stream_has(f, "sgi-l1-sn2/links"));
    g_assert_false(stream_has(f, "sgi-l1-sn2/upper-links"));
}

static void test_brick_stream(Brick *b, gconstpointer data)
{
    g_assert_true(stream_has(&b->link[0], "sgi-l1-sn2/links"));
    g_assert_false(stream_has(&b->link[0], "sgi-l1-sn2/upper-links"));
}

static void test_four_link_stream(Brick *b, gconstpointer data)
{
    g_assert_true(stream_has(&b->link[0], "sgi-l1-sn2/links"));
    g_assert_true(stream_has(&b->link[0], "sgi-l1-sn2/upper-links"));
}

/* The routers' channels migrate: a reply queued for router B survives. */
static void test_router_links_migration(Brick *b, gconstpointer data)
{
    const uint32_t slab = 5;
    Fixture *f = &b->router[1];

    g_assert_true(stream_has(&b->link[0], "sgi-l1-sn2/router-links"));
    set_room(f, 0);
    send_request(f, 5, 0x000e, 0, NULL, 0);
    migrate(&b->link[0]);
    set_room(f, 4096);
    qemu_chr_fe_accept_input(&f->uart);
    expect_ints(f, 1, &slab);
}

/*
 * A reset clears a router channel's length but not its bytes, so only a
 * different reply sent in between shows whether the saved bytes come back.
 */
static void test_router_links_migrate_bytes(Brick *b, gconstpointer data)
{
    const uint32_t slab = 5;
    Fixture *f = &b->router[1];
    g_autoptr(GByteArray) saved = NULL;

    set_room(f, 0);
    send_request(f, 5, 0x000e, 0, NULL, 0);
    saved = migrate_save(&b->link[0]);
    device_cold_reset(b->link[0].dev);
    send_request(f, 5, 0x0010, 0, NULL, 0);
    set_room(f, 4096);
    qemu_chr_fe_accept_input(&f->uart);
    g_byte_array_set_size(f->rx, 0);
    migrate_load(&b->link[0], saved);
    qemu_chr_fe_accept_input(&f->uart);
    expect_ints(f, 1, &slab);
}

/* A brick without routers sends no router subsection. */
static void test_no_router_stream(Brick *b, gconstpointer data)
{
    g_assert_false(stream_has(&b->link[0], "sgi-l1-sn2/router-links"));
}

/* A router's mailbox sends 8-byte words padded with 0x7e and reads the same. */
static void send_words(Fixture *f, const uint8_t *payload, unsigned len)
{
    g_autoptr(GByteArray) wire = encode(payload, len);

    while (wire->len % 8) {
        g_byte_array_append(wire, (const uint8_t *)"\x7e", 1);
    }
    for (unsigned i = 0; i < wire->len; i += 8) {
        send_bytes(f, wire->data + i, 8);
    }
}

static void test_mailbox(Brick *b, gconstpointer data)
{
    const uint8_t module[] = { 5, 0x0f, 0xff, 0xf0, 0x06, 0x00, 0x03, 0x00 };
    const uint32_t value[] = { (1 << 6) | 1, 'O' };
    Fixture *f = &b->link[0];
    g_autoptr(GByteArray) want = NULL;
    uint8_t reply[6 + 10] = { 0x25, 0, 0, 0, 0, 2 };

    put_int(reply + 6, value[0]);
    put_int(reply + 11, value[1]);
    want = encode(reply, sizeof(reply));
    /* One word of reply room at a time, as the mailbox's busy bit allows. */
    set_room(f, 8);
    send_words(f, module, sizeof(module));
    g_assert_cmpuint(f->rx->len, ==, 8);
    while (f->rx->len < want->len) {
        set_room(f, 8);
        qemu_chr_fe_accept_input(&f->uart);
    }
    expect_wire(f, want->data, want->len);
    set_room(f, 4096);
}

/* Each link has its own reply queue: a full UART does not hold the other. */
static void test_link_queues(Brick *b, gconstpointer data)
{
    const uint32_t slab = 1;

    set_room(&b->link[0], 0);
    send_request(&b->link[0], 5, 0x000e, 0, NULL, 0);
    send_request(&b->link[1], 5, 0x000e, 0, NULL, 0);
    expect_ints(&b->link[1], 1, &slab);
    g_assert_cmpuint(b->link[0].rx->len, ==, 0);
    set_room(&b->link[0], 4096);
    qemu_chr_fe_accept_input(&b->link[0].uart);
    expect_ints(&b->link[0], 1, (const uint32_t[]){ 0 });
}

/* Link n answers slab n, and every link the same all-slab reply. */
static void test_four_link_identity(Brick *b, gconstpointer data)
{
    /* Nodes, processors, then presence and enable of each of four slabs. */
    const uint32_t presence[] = { 4, 4, 5, 5, 1, 1, 1, 1, 0, 0 };
    const uint32_t slot[] = { 0, 0x40 };

    for (unsigned link = 0; link < 4; link++) {
        Fixture *f = &b->link[link];

        send_request(f, 5, 0x000e, 0, NULL, 0);
        expect_ints(f, 1, &link);
        send_request(f, 5, 0x0010, 0, NULL, 0);
        expect_ints(f, 10, presence);
        send_request(f, 5, 0x0013, 0, NULL, 0);
        expect_ints(f, 2, slot);
    }
}

/* Each link's DIMM property reaches its own node. */
static void test_four_link_spd(Brick *b, gconstpointer data)
{
    for (unsigned link = 0; link < 4; link++) {
        send_eeprom(&b->link[link], 8, 4, 0, 48);
        if (link == 2) {
            expect_status(&b->link[link], -104);
        } else {
            expect_spd(&b->link[link], 0, 48, 208);
        }
    }
}

/* Keys follow the lowest slab at console index 4, over all four slabs. */
static void test_four_link_console(Brick *b, gconstpointer data)
{
    g_autofree char *text = NULL;

    console_write("\x04");
    node_prints(b, 3, 4, "D>");
    console_write("k");
    expect_key(&b->link[3], 4);
    node_prints(b, 2, 4, "C>");
    console_write("k");
    expect_key(&b->link[2], 4);
    /* Slab 3 stays at 4 while slab 2 leaves: the keys go back to it. */
    node_prints(b, 2, 6, ".");
    console_write("k");
    expect_key(&b->link[3], 4);
    /* Slab 1 at 4 is the lowest again. */
    node_prints(b, 1, 4, "B>");
    console_write("k");
    expect_key(&b->link[1], 4);
    text = console_text();
    g_assert_cmpstr(text, ==, "D>C>.B>");
    for (unsigned link = 0; link < 4; link++) {
        g_assert_cmpuint(b->link[link].rx->len, ==, 0);
    }
}

/* A request half sent to slab 3 and a reply queued for slab 2 survive. */
static void test_four_link_migration(Brick *b, gconstpointer data)
{
    static const uint8_t reply[] = { 0x22, 0, 0, 0, 0, 2,
                                     0, 0, 0, 0, 0x41, 0, 0, 0, 0, 0x40 };
    const uint32_t slab = 2;
    Fixture *queued = &b->link[2];

    set_room(queued, 0);
    send_request(queued, 5, 0x000e, 0, NULL, 0);
    send_bytes(&b->link[3], identity, 6);
    migrate(&b->link[0]);
    send_bytes(&b->link[3], identity + 6, sizeof(identity) - 6);
    expect_reply(&b->link[3], reply, sizeof(reply));
    set_room(queued, 4096);
    qemu_chr_fe_accept_input(&queued->uart);
    expect_ints(queued, 1, &slab);
}

/* Unset per-link properties: one processor and DIMMs on every node. */
static void test_default_links(Brick *b, gconstpointer data)
{
    const uint32_t presence[] = { 4, 4, 1, 1, 1, 1, 1, 1, 1, 1 };

    for (unsigned link = 0; link < 4; link++) {
        send_request(&b->link[link], 5, 0x0010, 0, NULL, 0);
        expect_ints(&b->link[link], 10, presence);
        send_eeprom(&b->link[link], 8, 4, 0, 48);
        expect_spd(&b->link[link], 0, 48, 208);
    }
}

/* The module word and slot 0 are the brick's; only the letter follows type. */
static void expect_type(Fixture *f, uint8_t controller, uint32_t type)
{
    const uint32_t module[] = { (1 << 6) | 1, type };
    const uint32_t slot[] = { 0, type };

    send_request_to(f, 5, controller, 0x0003, 0, NULL, 0);
    expect_ints(f, 2, module);
    send_request_to(f, 5, controller, 0x0013, 0, NULL, 0);
    expect_ints(f, 2, slot);
}

/* Controller type 4 answers the I/O brick's letter, type 0 the brick's. */
static void test_io_brick_type(Brick *b, gconstpointer data)
{
    for (unsigned link = 0; link < 4; link++) {
        expect_type(&b->link[link], 0, 0x35);
        expect_type(&b->link[link], 4, 0x3d);
    }
}

/* With io-brick-type unset the I/O brick's word answers the brick's letter. */
static void test_io_brick_type_default(Brick *b, gconstpointer data)
{
    for (unsigned link = 0; link < 4; link++) {
        expect_type(&b->link[link], 4, 0x40);
    }
}

/* Other controller types keep the brick's answer and are logged. */
static void test_controller_type_logged(Brick *b, gconstpointer data)
{
    uint8_t task3[40] = { 0x12, 0x3f, 0xff, 0xf0, 0x03, 0x00, 0x00, 1 };
    g_autofree char *log = NULL;

    expect_type(&b->link[0], 0, 0x40);
    expect_type(&b->link[0], 4, 0x40);
    expect_type(&b->link[0], 3, 0x40);
    /* Only task 6 is answered as type 0: a task-3 word is refused, unlogged. */
    send_packet(&b->link[0], task3, 8 + put_string(task3 + 8, "* rst"));
    g_assert_cmpuint(b->link[0].rx->len, ==, 0);
    log = read_log(&b->link[0]);
    expect_count(log, "controller type 3 answered as type 0", 2);
    expect_count(log, "unsupported request link=0 index=18 "
                 "address=0x3ffff003", 1);
    expect_count(log, "controller type 0", 0);
    expect_count(log, "controller type 4", 0);
}

/* Three links: the fourth does not exist, and slab 2 migrates. */
static void test_three_links(Brick *b, gconstpointer data)
{
    static const uint8_t reply[] = { 0x22, 0, 0, 0, 0, 2,
                                     0, 0, 0, 0, 0x41, 0, 0, 0, 0, 0x40 };
    const uint32_t presence[] = { 3, 3, 1, 1, 1, 1, 1, 1 };
    const uint32_t slab = 2;

    g_assert_nonnull(sgi_l1_sn2_link_at(SGI_L1_SN2(b->link[0].dev), 2));
    g_assert_null(sgi_l1_sn2_link_at(SGI_L1_SN2(b->link[0].dev), 3));
    send_request(&b->link[2], 5, 0x000e, 0, NULL, 0);
    expect_ints(&b->link[2], 1, &slab);
    send_request(&b->link[2], 5, 0x0010, 0, NULL, 0);
    expect_ints(&b->link[2], 8, presence);
    g_assert_true(stream_has(&b->link[0], "sgi-l1-sn2/upper-links"));
    send_bytes(&b->link[2], identity, 6);
    migrate(&b->link[0]);
    send_bytes(&b->link[2], identity + 6, sizeof(identity) - 6);
    expect_reply(&b->link[2], reply, sizeof(reply));
}

static void test_link_realize(void)
{
    static const struct {
        uint32_t links;
        const char *name;
        uint32_t value;
    } bad[] = {
        { 2, "links", 0 }, { 2, "links", 5 }, { 2, "link1-cpus", 3 },
        { 3, "link2-cpus", 3 }, { 4, "link3-cpus", 3 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
        DeviceState *dev = qdev_new(TYPE_SGI_L1_SN2);
        Error *err = NULL;

        /* A link's count only matters when the link exists. */
        qdev_prop_set_uint32(dev, "links", bad[i].links);
        qdev_prop_set_uint32(dev, bad[i].name, bad[i].value);
        g_assert_false(qdev_realize(dev, NULL, &err));
        g_assert_nonnull(err);
        error_free(err);
        object_unref(OBJECT(dev));
    }
}

/* The slab joins the identity word at bits 18:16, ahead of the partition. */
static void test_identity_slab(void)
{
    g_assert_cmphex(sgi_l1_sn2_identity_word_slab(1, 1, 1, 0), ==,
                    0x0411006c);
    g_assert_cmphex(sgi_l1_sn2_identity_word_slab(1, 1, 0, 0), ==,
                    sgi_l1_sn2_identity_word(1, 1, 0));
}

int main(int argc, char **argv)
{
    Object *machine;

    g_test_init(&argc, &argv, NULL);
    qemu_init_main_loop(&error_abort);
    module_call_init(MODULE_INIT_QOM);
    type_register_static(&stall_chr_info);
    machine = object_property_add_new_container(object_get_root(), "machine");
    object_property_add_new_container(machine, "unattached");
#define ADD(name, fn) \
    g_test_add("/sgi-sn2-l1/" name, Fixture, NULL, setup, fn, teardown)
    g_test_add("/sgi-sn2-l1/node-identity-placed", Fixture, NULL,
               setup_placed, test_node_identity_placed, teardown);
    g_test_add_func("/sgi-sn2-l1/node-identity", test_node_identity);
    g_test_add("/sgi-sn2-l1/two-cpus", Fixture, NULL, setup_two_cpus,
               test_two_cpus, teardown);
    ADD("vectors", test_vectors);
    ADD("crc-and-recovery", test_crc_and_recovery);
    ADD("malformed-arguments", test_malformed_arguments);
    ADD("request-without-a-count", test_request_without_a_count);
    ADD("length-limit", test_length_limit);
    ADD("flags", test_flags);
    ADD("classes-and-chunks", test_classes_and_chunks);
    g_test_add_func("/sgi-sn2-l1/console-text", test_console_text);
    g_test_add_func("/sgi-sn2-l1/console-bytes", test_console_bytes);
    g_test_add_func("/sgi-sn2-l1/operator-mode", test_operator_mode);
    g_test_add_func("/sgi-sn2-l1/migration-in-operator-mode",
                    test_migration_in_operator_mode);
    g_test_add_func("/sgi-sn2-l1/console-full-frames",
                    test_console_full_frames);
    g_test_add_func("/sgi-sn2-l1/console-reader-stalls",
                    test_console_reader_stalls);
    ADD("reset", test_reset);
    ADD("one-link-stream", test_one_link_stream);
    ADD("display", test_display);
    ADD("version-report-estimate", test_version_report_estimate);
    ADD("plain-requests", test_plain_requests);
    ADD("spd", test_spd);
    ADD("eeprom-ranges", test_eeprom_ranges);
    ADD("board-area", test_board_area);
    ADD("event-subchannel", test_event_subchannel);
    ADD("reboot", test_reboot);
    ADD("time", test_time);
    ADD("reply-queue-full", test_reply_queue_full);
    ADD("fifo-flow", test_fifo_flow);
    ADD("pending-reply-reset", test_pending_reply_reset);
    ADD("pending-reply-migration", test_pending_reply_migration);
    ADD("migration-full-frame", test_migration_full_frame);
#undef ADD
    g_test_add_func("/sgi-sn2-l1/realize-failures", test_realize_failures);
    for (unsigned i = 1; i < sizeof(typed); i++) {
        g_autofree char *name = g_strdup_printf("/sgi-sn2-l1/migration/%u", i);

        g_test_add(name, Fixture, GUINT_TO_POINTER(i), setup,
                   test_migration, teardown);
    }
    g_test_add_func("/sgi-sn2-l1/link-realize", test_link_realize);
    g_test_add_func("/sgi-sn2-l1/identity-slab", test_identity_slab);
#define BRICK(name, config, fn) \
    g_test_add("/sgi-sn2-l1/brick/" name, Brick, &config, setup_brick, fn, \
               teardown_brick)
    BRICK("identity", cbrick, test_link_identity);
    BRICK("spd", stand_in, test_link_spd);
    BRICK("version-processorless", stand_in, test_version_processorless);
    BRICK("version-router", mailbox, test_version_router);
    BRICK("l2-probe", cbrick, test_l2_probe);
    BRICK("l2-probe-one-link", mailbox, test_l2_probe);
    BRICK("l2-probe-four-links", crbrick, test_l2_probe);
    BRICK("remote-requests", stand_in, test_remote_requests);
    BRICK("unlisted-refused", cbrick, test_unlisted_refused);
    BRICK("console-routing", cbrick, test_console_routing);
    BRICK("console-retarget-dropped", cbrick, test_console_retarget_dropped);
    BRICK("console-reset", cbrick, test_console_reset);
    BRICK("queued-reply", cbrick, test_brick_queued_reply);
    BRICK("stream", cbrick, test_brick_stream);
    BRICK("migration", cbrick, test_brick_migration);
    BRICK("queues", cbrick, test_link_queues);
    BRICK("mailbox", mailbox, test_mailbox);
    BRICK("four-link-identity", crbrick, test_four_link_identity);
    BRICK("four-link-spd", crbrick, test_four_link_spd);
    BRICK("four-link-console", crbrick, test_four_link_console);
    BRICK("four-link-migration", crbrick, test_four_link_migration);
    BRICK("four-link-stream", crbrick, test_four_link_stream);
    BRICK("router-links-migration", crbrick_routers,
          test_router_links_migration);
    BRICK("router-links-migrate-bytes", crbrick_routers,
          test_router_links_migrate_bytes);
    BRICK("no-router-stream", crbrick, test_no_router_stream);
    BRICK("three-links", three_links, test_three_links);
    BRICK("default-links", default_links, test_default_links);
    BRICK("io-brick-type", io_brick, test_io_brick_type);
    BRICK("io-brick-type-default", crbrick, test_io_brick_type_default);
    BRICK("controller-type-logged", crbrick, test_controller_type_logged);
    static const char *const letter_names[] = { "l", "caret", "b", "o", "D" };

    for (unsigned i = 0; i < ARRAY_SIZE(slot_letters); i++) {
        g_autofree char *name = g_strdup_printf("/sgi-sn2-l1/brick/"
                                                "slot-letter-%s",
                                                letter_names[i]);

        g_test_add(name, Brick, &slot_letters[i], setup_brick,
                   test_slot_letter, teardown_brick);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(spd_cases); i++) {
        g_autofree char *name = g_strdup_printf("/sgi-sn2-l1/brick/"
                                                "spd-type-%s",
                                                spd_cases[i].name);

        g_test_add(name, Brick, &spd_cases[i], setup_brick, test_brick_spd,
                   teardown_brick);
    }
    g_test_add_func("/sgi-sn2-l1/spd-ddr2-delta", test_spd_ddr2_delta);
#undef BRICK
    return g_test_run();
}
