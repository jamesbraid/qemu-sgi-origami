/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's Seeq 8003 and the HPC1's Ethernet channels on a stand-in PROM,
 * with a socket pair as the wire.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-hpc1-regs.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"
#include "sgi-wait.h"
#include <sys/socket.h>

#define HPC1        UINT64_C(0x1fb80000)
#define MC_BANK0    UINT64_C(0x1fa000c4)
#define INT2_STATUS (HPC1 + 0x1c3)
#define ENET_BIT    0x08
#define PROM_SIZE   524288
#define RAM_BASE    UINT64_C(0x08000000)
#define TX_RING     (RAM_BASE + 0x1000)
#define RX_RING     (RAM_BASE + 0x2000)
#define TX_BUF      (RAM_BASE + 0x3000)
#define RX_BUF      (RAM_BASE + 0x4000)
#define DESC_SIZE   0x14
#define RX_COUNT    0x5ed
#define EOP         0x80000000u
#define OWN         0x40000000u
#define INTR        0x8000u
#define EOC         0x80000000u

/* Seeq registers in their 32-bit slots, and the bits used below. */
#define SEEQ(n)     (HPC1 + 0x100 + 4 * (n))
#define RX_CMD      6
#define TX_CMD      7
#define MODE_STATION   0x80
#define MODE_MULTICAST 0xc0
#define MODE_ALL       0x40
#define MODE_OFF       0x00
#define RX_GOOD_EN  0x3e
#define TX_OK_EN    0x0f
#define BANK_GAP    0x40

static const uint8_t station[6] = { 0x08, 0x00, 0x69, 0x12, 0x34, 0x56 };
static const uint8_t other[6] = { 0x08, 0x00, 0x69, 0x65, 0x43, 0x21 };
static const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const uint8_t multicast[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0x01 };

static char *tmpdir;

typedef struct Wire {
    QTestState *qts;
    int host;
} Wire;

static char *write_prom(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(tmpdir, "spin.bin", NULL);

    stl_be_p(image, 0x1000ffff);
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

static uint32_t rd(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, HPC1 + off);
}

static void wr(QTestState *qts, unsigned off, uint32_t value)
{
    qtest_writel(qts, HPC1 + off, value);
}

/* The chip's register @n: a word store with the byte in bits 7:0. */
static void seeq_wr(QTestState *qts, unsigned n, uint8_t value)
{
    qtest_writel(qts, SEEQ(n), value);
}

static uint32_t seeq_rd(QTestState *qts, unsigned n)
{
    return qtest_readl(qts, SEEQ(n));
}

/* The reset the PROM and the kernel give, then a station address and modes. */
static void chip_init(QTestState *qts, const uint8_t *mac, unsigned mode,
                      unsigned tx_enables)
{
    wr(qts, HPC1_ENET_CTL_OFFSET, 7);
    wr(qts, HPC1_ENET_CTL_OFFSET, 4);
    seeq_wr(qts, TX_CMD, 0);
    for (int i = 0; i < 6; i++) {
        seeq_wr(qts, i, mac[i]);
    }
    seeq_wr(qts, TX_CMD, tx_enables);
    seeq_wr(qts, RX_CMD, mode | RX_GOOD_EN);
}

static Wire start(const char *extra)
{
    g_autofree char *prom = write_prom();
    int sv[2];
    Wire w;

    g_assert_cmpint(socketpair(PF_UNIX, SOCK_STREAM, 0, sv), ==, 0);
    w.qts = qtest_initf("-M indigo-r4000 -bios %s -nic socket,fd=%d %s", prom, sv[1],
                        extra);
    w.host = sv[0];
    /* Bank 0 at 128 MiB, so the descriptors have memory to live in. */
    qtest_writel(w.qts, MC_BANK0, 0x3f200000);
    return w;
}

static void finish(Wire *w)
{
    qtest_quit(w->qts);
    close(w->host);
}

/* The socket backend's framing: a network-order length per frame. */
static void send_frame(Wire *w, const uint8_t *buf, size_t len)
{
    uint32_t hdr = htonl((uint32_t)len);

    g_assert_cmpint(send(w->host, &hdr, sizeof(hdr), 0), ==, (int)sizeof(hdr));
    g_assert_cmpint(send(w->host, buf, len, 0), ==, (int)len);
}

static size_t recv_frame(Wire *w, uint8_t *buf, size_t size)
{
    struct timeval tv = { .tv_sec = 20 };
    uint32_t hdr;
    size_t len;

    g_assert_cmpint(setsockopt(w->host, SOL_SOCKET, SO_RCVTIMEO, &tv,
                               sizeof(tv)), ==, 0);
    g_assert_cmpint(recv(w->host, &hdr, sizeof(hdr), 0), ==, (int)sizeof(hdr));
    len = ntohl(hdr);
    g_assert_cmpint(len, <=, size);
    g_assert_cmpint(recv(w->host, buf, len, 0), ==, (int)len);
    return len;
}

/* A frame to @dest of @len bytes, a pattern in the payload. */
static void build_frame(uint8_t *frame, const uint8_t *dest, size_t len)
{
    memcpy(frame, dest, 6);
    memcpy(frame + 6, other, 6);
    frame[12] = 0x08;
    frame[13] = 0x00;
    for (size_t i = 14; i < len; i++) {
        frame[i] = i * 7;
    }
}

/* Descriptor @i of the ring at @ring: three words, the fourth is software's. */
static void desc_set(QTestState *qts, uint64_t ring, unsigned i, uint32_t w0,
                     uint64_t buf, bool eoc, unsigned n)
{
    uint64_t at = ring + i * DESC_SIZE;

    qtest_writel(qts, at, w0);
    qtest_writel(qts, at + 4, buf | (eoc ? EOC : 0));
    qtest_writel(qts, at + 8, ring + ((i + 1) % n) * DESC_SIZE);
}

/* @n receive descriptors of RX_COUNT bytes, the last one ending the chain. */
static void rx_ring(QTestState *qts, unsigned n, uint32_t extra)
{
    for (unsigned i = 0; i < n; i++) {
        desc_set(qts, RX_RING, i, EOP | OWN | extra | RX_COUNT,
                 RX_BUF + i * 0x800, i == n - 1, n);
    }
    wr(qts, HPC1_ENET_RCV_NEXT_DESC_OFFSET, RX_RING);
    wr(qts, HPC1_ENET_RCV_CUR_DESC_OFFSET, RX_RING);
    wr(qts, HPC1_ENET_RCV_STATUS_OFFSET,
       HPC1_ENET_RCV_STATUS_RX_ACTIVE_INPLACE);
}

/* Wait for the descriptor at @at to lose the flags the drivers poll. */
static void wait_done(QTestState *qts, uint64_t at)
{
    SgiWait w;

    sgi_wait_start(&w, "descriptor %" PRIx64, at);
    while (qtest_readl(qts, at) & (EOP | OWN)) {
        sgi_wait_pause(&w, 1000);
    }
}

/* Check descriptor @i of the receive ring took a frame of @len bytes. */
static void check_received(QTestState *qts, unsigned i, const uint8_t *frame,
                           size_t len)
{
    g_autofree uint8_t *got = g_malloc(len + 3);
    uint32_t w0;

    wait_done(qts, RX_RING + i * DESC_SIZE);
    w0 = qtest_readl(qts, RX_RING + i * DESC_SIZE);
    g_assert_cmphex(w0 & 0x1fff, ==, RX_COUNT - (len + 3));
    qtest_memread(qts, RX_BUF + i * 0x800, got, len + 3);
    g_assert_cmpuint(got[0], ==, 0);
    g_assert_cmpuint(got[1], ==, 0);
    g_assert_cmpint(memcmp(got + 2, frame, len), ==, 0);
    /* End of frame and good frame. */
    g_assert_cmphex(got[len + 2], ==, 0x30);
}

static uint32_t received_count(QTestState *qts, unsigned n)
{
    uint32_t done = 0;

    for (unsigned i = 0; i < n; i++) {
        done += !(qtest_readl(qts, RX_RING + i * DESC_SIZE) & EOP);
    }
    return done;
}

static void test_reset_probe(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;

    /* The probe's guarded writes land in two separate 32-bit registers. */
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, 0xaaaa);
    wr(qts, HPC1_ENET_RCV_NEXT_DESC_OFFSET, 0x5555);
    g_assert_cmphex(rd(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET), ==, 0xaaaa);
    g_assert_cmphex(rd(qts, HPC1_ENET_RCV_NEXT_DESC_OFFSET), ==, 0x5555);
    /* Reset pulse: 1, a wait, 0; then the transmit status reads 0x80. */
    seeq_wr(qts, TX_CMD, 0x0f);
    wr(qts, HPC1_ENET_CTL_OFFSET, 1);
    wr(qts, HPC1_ENET_CTL_OFFSET, 0);
    g_assert_cmphex(seeq_rd(qts, TX_CMD), ==, 0x80);
    g_assert_cmphex(seeq_rd(qts, RX_CMD), ==, 0x80);
    /* Register 0 reads zero after a reset: the 80C03 collision counter. */
    g_assert_cmphex(seeq_rd(qts, 0), ==, 0);
    /* The kernel's sequence, and the byte lane NetBSD uses. */
    wr(qts, HPC1_ENET_CTL_OFFSET, 7);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET) & 3, ==, 1);
    wr(qts, HPC1_ENET_CTL_OFFSET, 4);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET), ==, 4);
    qtest_writeb(qts, SEEQ(TX_CMD) + 3, 0x0f);
    g_assert_cmphex(qtest_readb(qts, SEEQ(TX_CMD) + 3), ==, 0x80);
    finish(&w);
}

/*
 * One frame per destination kind, then one every mode but "off" takes; the
 * socket keeps order, so when it lands the earlier ones were filtered.
 */
static void test_filter(void)
{
    static const struct {
        unsigned mode;
        bool station, broadcast, multicast, stranger;
    } modes[] = {
        { MODE_OFF,       false, false, false, false },
        { MODE_ALL,       true,  true,  true,  true  },
        { MODE_STATION,   true,  true,  false, false },
        { MODE_MULTICAST, true,  true,  true,  false },
    };
    const uint8_t *dest[] = { station, broadcast, multicast, other };
    uint8_t frame[64];

    for (size_t m = 0; m < ARRAY_SIZE(modes); m++) {
        const bool passes[] = { modes[m].station, modes[m].broadcast,
                                modes[m].multicast, modes[m].stranger };
        Wire w = start("");
        unsigned expected = 0;

        chip_init(w.qts, station, modes[m].mode, TX_OK_EN);
        rx_ring(w.qts, 6, 0);
        for (int i = 0; i < 4; i++) {
            build_frame(frame, dest[i], sizeof(frame));
            send_frame(&w, frame, sizeof(frame));
            expected += passes[i];
        }
        build_frame(frame, station, sizeof(frame));
        send_frame(&w, frame, sizeof(frame));
        if (modes[m].mode == MODE_OFF) {
            g_usleep(300000);
            g_assert_cmpuint(received_count(w.qts, 6), ==, 0);
        } else {
            check_received(w.qts, expected, frame, sizeof(frame));
            g_assert_cmpuint(received_count(w.qts, 6), ==, expected + 1);
        }
        finish(&w);
    }
}

/* Registers 0 to 5 follow the bank the transmit command selects. */
static void test_banks(void)
{
    Wire w = start("");
    uint8_t frame[64];

    chip_init(w.qts, other, MODE_STATION, TX_OK_EN);
    /* Bank 2 takes the gap and control bytes, not the address. */
    seeq_wr(w.qts, TX_CMD, BANK_GAP);
    for (int i = 0; i < 6; i++) {
        seeq_wr(w.qts, i, station[i]);
    }
    seeq_wr(w.qts, TX_CMD, TX_OK_EN);
    rx_ring(w.qts, 2, 0);
    build_frame(frame, station, sizeof(frame));
    send_frame(&w, frame, sizeof(frame));
    build_frame(frame, other, sizeof(frame));
    send_frame(&w, frame, sizeof(frame));
    check_received(w.qts, 0, frame, sizeof(frame));
    g_assert_cmpuint(received_count(w.qts, 2), ==, 1);
    finish(&w);
}

static void test_receive(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[1514];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    rx_ring(qts, 3, 0);
    g_assert_cmphex(rd(qts, HPC1_ENET_RCV_STATUS_OFFSET) & 0x4000, ==, 0x4000);

    build_frame(frame, station, 100);
    send_frame(&w, frame, 100);
    check_received(qts, 0, frame, 100);
    /* The channel copies the chip's receive status. */
    g_assert_cmphex(rd(qts, HPC1_ENET_RCV_STATUS_OFFSET) >> 8 & 0x3f, ==, 0x30);

    /* A frame under 60 bytes is padded to 60 on its way in. */
    build_frame(frame, broadcast, 42);
    send_frame(&w, frame, 42);
    memset(frame + 42, 0, 18);
    check_received(qts, 1, frame, 60);

    /* The largest frame the buffer holds, then the end of the chain. */
    build_frame(frame, station, 1514);
    send_frame(&w, frame, 1514);
    check_received(qts, 2, frame, 1514);
    g_assert_cmphex(rd(qts, HPC1_ENET_RCV_STATUS_OFFSET) & 0x4000, ==, 0);
    g_assert_cmphex(rd(qts, HPC1_ENET_RCV_CUR_DESC_OFFSET), ==,
                    RX_RING + 2 * DESC_SIZE);
    finish(&w);
}

static void wait_overflow(QTestState *qts)
{
    SgiWait w;

    sgi_wait_start(&w, "receive overflow flag");
    while (!(rd(qts, HPC1_ENET_CTL_OFFSET) & 8)) {
        sgi_wait_pause(&w, 1000);
    }
}

/* With no active channel or a descriptor too small, the frame is lost. */
static void test_overrun(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[256];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    build_frame(frame, station, 100);
    send_frame(&w, frame, 100);
    wait_overflow(qts);
    wr(qts, HPC1_ENET_CTL_OFFSET, 8 | 4);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET) & 8, ==, 0);

    /* A 64-byte descriptor does not hold a 100-byte frame and stays queued. */
    desc_set(qts, RX_RING, 0, EOP | OWN | 64, RX_BUF, true, 1);
    wr(qts, HPC1_ENET_RCV_NEXT_DESC_OFFSET, RX_RING);
    wr(qts, HPC1_ENET_RCV_STATUS_OFFSET,
       HPC1_ENET_RCV_STATUS_RX_ACTIVE_INPLACE);
    send_frame(&w, frame, 100);
    wait_overflow(qts);
    g_assert_cmphex(qtest_readl(qts, RX_RING) & (EOP | OWN), ==, EOP | OWN);
    g_assert_cmphex(rd(qts, HPC1_ENET_RCV_STATUS_OFFSET) & 0x4000, ==, 0x4000);
    /* A 61-byte frame, 64 with the two lead bytes and the status, fits. */
    build_frame(frame, station, 61);
    send_frame(&w, frame, 61);
    wait_done(qts, RX_RING);
    g_assert_cmphex(qtest_readl(qts, RX_RING) & 0x1fff, ==, 0);
    finish(&w);
}

static void test_transmit(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[128], got[128];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    build_frame(frame, broadcast, 100);
    qtest_memwrite(qts, TX_BUF, frame, 100);
    /* A frame in two buffers, then a second frame ending the chain. */
    desc_set(qts, TX_RING, 0, 14, TX_BUF, false, 3);
    desc_set(qts, TX_RING, 1, EOP | 86, TX_BUF + 14, false, 3);
    desc_set(qts, TX_RING, 2, EOP | OWN | 100, TX_BUF, true, 3);
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);

    g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 100);
    g_assert_cmpint(memcmp(got, frame, 100), ==, 0);
    g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 100);
    g_assert_cmpint(memcmp(got, frame, 100), ==, 0);
    /* The channel stopped at the chain's end, handed the descriptors back. */
    g_assert_cmphex(rd(qts, HPC1_ENET_XMIT_STATUS_OFFSET), ==, 0x08 << 16);
    g_assert_cmphex(rd(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET), ==, TX_RING);
    g_assert_cmphex(qtest_readl(qts, TX_RING + 2 * DESC_SIZE), ==,
                    EOP | OWN | 100);
    g_assert_cmphex(rd(qts, HPC1_ENET_XMIT_CUR_FIRST_DESC_OFFSET), ==,
                    TX_RING + 2 * DESC_SIZE);
    /* The status the chip loaded reads back with old/new set. */
    g_assert_cmphex(seeq_rd(qts, TX_CMD), ==, 0x88);
    finish(&w);
}

/* The chain's first descriptor is read from the pointer the PROM left. */
/* Whether the transmit channel reads as running. */
static bool tx_running(QTestState *qts)
{
    return rd(qts, HPC1_ENET_XMIT_STATUS_OFFSET) &
           HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE;
}

static void expect_logged(const char *log_path, const char *text)
{
    g_autofree char *log = NULL;

    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, text));
}

/* A descriptor that points at itself, empty, must not hang the main loop. */
static void test_tx_empty_loop(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "tx-empty.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", log);
    Wire w = start(extra);
    QTestState *qts = w.qts;

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    desc_set(qts, TX_RING, 0, 0, TX_BUF, false, 1);
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
    alarm(30);
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
    alarm(0);
    g_assert_false(tx_running(qts));
    expect_logged(log, "Ethernet DMA: transmit frame of more than 32 descriptors");
    finish(&w);
    unlink(log);
}

/* A ring with no end of chain stops after 256 frames and says so. */
static void test_tx_ring_bound(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "tx-ring.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", log);
    Wire w = start(extra);
    QTestState *qts = w.qts;
    struct timeval tv = { .tv_sec = 1 };
    uint8_t frame[64], got[128];
    uint32_t hdr;

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    build_frame(frame, broadcast, 60);
    qtest_memwrite(qts, TX_BUF, frame, 60);
    desc_set(qts, TX_RING, 0, EOP | OWN | 60, TX_BUF, false, 1);
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
    alarm(60);
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
    for (int i = 0; i < 256; i++) {
        g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 60);
    }
    alarm(0);
    g_assert_false(tx_running(qts));
    expect_logged(log, "Ethernet DMA: transmit chain without an end");
    /* Nothing more is on the wire. */
    g_assert_cmpint(setsockopt(w.host, SOL_SOCKET, SO_RCVTIMEO, &tv,
                               sizeof(tv)), ==, 0);
    g_assert_cmpint(recv(w.host, &hdr, sizeof(hdr), 0), <, 0);
    /* Starting the channel again sends a fresh burst. */
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
    g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 60);
    finish(&w);
    unlink(log);
}

/*
 * An empty frame must not leave the channel running: the frame behind it and
 * a later chain still go out.
 */
static void test_tx_empty_frame(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[128], got[128];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    build_frame(frame, broadcast, 100);
    qtest_memwrite(qts, TX_BUF, frame, 100);
    for (int pass = 0; pass < 2; pass++) {
        desc_set(qts, TX_RING, 0, EOP | OWN, TX_BUF, false, 2);
        desc_set(qts, TX_RING, 1, EOP | OWN | 100, TX_BUF, true, 2);
        wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
        wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
           HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
        g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 100);
        g_assert_cmpint(memcmp(got, frame, 100), ==, 0);
        g_assert_false(tx_running(qts));
    }
    finish(&w);
}

/* Empty end-of-packet descriptors count against the per-start limit. */
static void test_tx_empty_ring(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "tx-empty-ring.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", log);
    Wire w = start(extra);
    QTestState *qts = w.qts;

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    desc_set(qts, TX_RING, 0, EOP | OWN, TX_BUF, false, 2);
    desc_set(qts, TX_RING, 1, EOP | OWN, TX_BUF, false, 2);
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
    alarm(30);
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
    alarm(0);
    g_assert_false(tx_running(qts));
    expect_logged(log, "Ethernet DMA: transmit chain without an end");
    finish(&w);
    unlink(log);
}

/* 2000 frames of every size through a ring a driver re-arms; none dropped. */
static void test_rx_stream(void)
{
    g_autofree char *log = g_build_filename(tmpdir, "rx-stream.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors -D %s", log);
    Wire w = start(extra);
    QTestState *qts = w.qts;
    static const unsigned ring = 8;
    uint8_t frame[1514];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    rx_ring(qts, ring, 0);
    for (unsigned k = 0; k < 2000; k++) {
        unsigned i = k % ring;
        size_t len = 60 + (k * 211) % 1455;

        build_frame(frame, k % 5 ? station : broadcast, len);
        send_frame(&w, frame, len);
        check_received(qts, i, frame, len);
        /* The driver's refill: flags and the full count back. */
        qtest_writel(qts, RX_RING + i * DESC_SIZE, EOP | OWN | RX_COUNT);
        if (i == ring - 1) {
            wr(qts, HPC1_ENET_RCV_NEXT_DESC_OFFSET, RX_RING);
            wr(qts, HPC1_ENET_RCV_STATUS_OFFSET,
               HPC1_ENET_RCV_STATUS_RX_ACTIVE_INPLACE);
        }
    }
    finish(&w);
    g_assert_true(g_file_test(log, G_FILE_TEST_EXISTS));
    {
        g_autofree char *text = NULL;

        g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
        g_assert_null(strstr(text, "Ethernet DMA"));
    }
    unlink(log);
}

/*
 * The IRIX 5.3 driver's closed ring reclaims only a head with bit 30 set, so
 * the channel must not clear it: 600 frames, descriptors left as written.
 */
static void test_tx_driver_ring(void)
{
    enum { RING = 256, STRIDE = 16 };
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[128], got[128];
    unsigned head = 0, free_count = RING - 1;

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    build_frame(frame, broadcast, 60);
    qtest_memwrite(qts, TX_BUF, frame, 60);
    for (unsigned i = 0; i < RING; i++) {
        uint64_t at = TX_RING + i * STRIDE;

        qtest_writel(qts, at, 0);
        qtest_writel(qts, at + 4, TX_BUF | EOC);
        qtest_writel(qts, at + 8, TX_RING + ((i + 1) % RING) * STRIDE);
        qtest_writel(qts, at + 12, 0);
    }
    for (unsigned k = 0; k < 600; k++) {
        unsigned post = (head + (RING - 1 - free_count)) % RING;
        uint64_t at = TX_RING + post * STRIDE;
        uint64_t head_at = TX_RING + head * STRIDE;

        /* Post one frame: bit 30, end of packet, interrupt, end of chain. */
        qtest_writel(qts, at, EOP | OWN | INTR | 60);
        qtest_writel(qts, at + 4, TX_BUF | EOC);
        qtest_writel(qts, at + 12, 0x1000 + k);
        free_count--;
        g_assert_false(tx_running(qts));
        wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, at);
        wr(qts, HPC1_ENET_XMIT_CUR_DESC_OFFSET, at);
        wr(qts, HPC1_ENET_XMIT_CUR_FIRST_DESC_OFFSET, at);
        wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
           HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
        g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 60);
        g_assert_false(tx_running(qts));
        g_assert_cmphex(rd(qts, HPC1_ENET_XMIT_CUR_FIRST_DESC_OFFSET), ==, at);
        /* The channel stops at the descriptor after the finished one. */
        g_assert_cmphex(rd(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET), ==,
                        TX_RING + ((post + 1) % RING) * STRIDE);
        /* The driver's reclaim: the head must still be posted. */
        g_assert_cmphex(qtest_readl(qts, head_at) & OWN, ==, OWN);
        g_assert_cmphex(qtest_readl(qts, head_at + 12), ==, 0x1000 + k);
        qtest_writel(qts, head_at, 0);
        qtest_writel(qts, head_at + 12, 0);
        head = (head + 1) % RING;
        free_count++;
    }
    g_assert_cmpuint(free_count, ==, RING - 1);
    finish(&w);
}

static void test_descriptor_little(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[64], got[64], d[12];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    wr(qts, HPC1_ENDIAN_OFFSET, HPC1_ENDIAN_ENET_LITTLE_INPLACE);
    build_frame(frame, broadcast, 64);
    qtest_memwrite(qts, TX_BUF, frame, 64);
    stl_le_p(d, EOP | OWN | 64);
    stl_le_p(d + 4, TX_BUF | EOC);
    stl_le_p(d + 8, TX_RING);
    qtest_memwrite(qts, TX_RING, d, sizeof(d));
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
    g_assert_cmpuint(recv_frame(&w, got, sizeof(got)), ==, 64);
    g_assert_cmpint(memcmp(got, frame, 64), ==, 0);
    /* The channel leaves transmit descriptors as the driver wrote them. */
    qtest_memread(qts, TX_RING, d, 4);
    g_assert_cmphex((uint32_t)ldl_le_p(d), ==, EOP | OWN | 64);
    finish(&w);
}

static void test_interrupt(void)
{
    Wire w = start("");
    QTestState *qts = w.qts;
    uint8_t frame[64];

    chip_init(qts, station, MODE_STATION, TX_OK_EN);
    rx_ring(qts, 4, 0);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & ENET_BIT, ==, 0);
    /* The chip's good-frame enable raises the channel's interrupt. */
    build_frame(frame, station, 64);
    send_frame(&w, frame, 64);
    wait_done(qts, RX_RING);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET) & 2, ==, 2);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & ENET_BIT, ==, ENET_BIT);
    wr(qts, HPC1_ENET_CTL_OFFSET, 2 | 4);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET), ==, 4);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & ENET_BIT, ==, 0);

    /* With every chip enable clear only a descriptor's own flag asks. */
    seeq_wr(qts, RX_CMD, MODE_STATION);
    send_frame(&w, frame, 64);
    wait_done(qts, RX_RING + DESC_SIZE);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET) & 2, ==, 0);
    qtest_memwrite(qts, TX_BUF, frame, 64);
    desc_set(qts, TX_RING, 0, EOP | OWN | INTR | 64, TX_BUF, true, 1);
    seeq_wr(qts, TX_CMD, 0);
    wr(qts, HPC1_ENET_XMIT_NEXT_DESC_OFFSET, TX_RING);
    wr(qts, HPC1_ENET_XMIT_STATUS_OFFSET,
       HPC1_ENET_XMIT_STATUS_TX_ACTIVE_INPLACE);
    g_assert_cmphex(rd(qts, HPC1_ENET_CTL_OFFSET) & 2, ==, 2);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & ENET_BIT, ==, ENET_BIT);
    /* A reset drops it. */
    wr(qts, HPC1_ENET_CTL_OFFSET, 7);
    g_assert_cmphex(qtest_readb(qts, INT2_STATUS) & ENET_BIT, ==, 0);
    finish(&w);
}

/* Words 125 to 127 of the EEPROM, as the PROM reads its station address. */
static uint16_t eeprom_word(QTestState *qts, unsigned word)
{
    const uint64_t aux = HPC1 + HPC1_AUX_OFFSET + 3;
    uint32_t op = (HPC1_EEPROM_OP_READ | word << 5) >> 5;
    uint16_t value = 0;
    unsigned cs = HPC1_AUX_EEPROM_CS_INPLACE, sk = HPC1_AUX_EEPROM_SK_INPLACE;

    qtest_writeb(qts, aux, 0);
    qtest_writeb(qts, aux, cs);
    qtest_writeb(qts, aux, cs | sk);
    for (int i = 10; i >= 0; i--) {
        unsigned di = (op >> i & 1) ? HPC1_AUX_EEPROM_DI_INPLACE : 0;

        qtest_writeb(qts, aux, cs | sk | di);
        qtest_writeb(qts, aux, cs | di);
        qtest_writeb(qts, aux, cs | sk | di);
    }
    qtest_writeb(qts, aux, cs | sk);
    for (int i = 0; i < 16; i++) {
        qtest_writeb(qts, aux, cs);
        qtest_writeb(qts, aux, cs | sk);
        value = value << 1 | (qtest_readb(qts, aux) >> 4 & 1);
    }
    return value;
}

static void test_station_address(void)
{
    g_autofree char *prom = write_prom();
    const char *refused[] = {
        qtest_qemu_binary(NULL), "-M", "indigo-r4000,mac=08:00:69:aa:bb:cc",
        "-bios", prom, "-nic", "user,mac=08:00:69:11:22:33", "-display", "none",
        "-S", "-qmp", "stdio", NULL,
    };
    QTestState *qts = qtest_initf("-M indigo-r4000,mac=08:00:69:aa:bb:cc -bios %s "
                                  "-nic user", prom);

    g_assert_cmphex(eeprom_word(qts, 125), ==, 0x0800);
    g_assert_cmphex(eeprom_word(qts, 126), ==, 0x69aa);
    g_assert_cmphex(eeprom_word(qts, 127), ==, 0xbbcc);
    qtest_quit(qts);

    assert_qtest_launch_rejected(refused,
                                 "conflicts with the machine's address");
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "seeq.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    Wire from = start("");
    Wire to = start("-incoming defer");
    uint8_t frame[64], second[64];

    chip_init(from.qts, station, MODE_STATION, TX_OK_EN);
    rx_ring(from.qts, 3, 0);
    build_frame(frame, station, 64);
    send_frame(&from, frame, 64);
    wait_done(from.qts, RX_RING);

    qtest_qmp_assert_success(to.qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    qtest_qmp_assert_success(to.qts, "{'execute': 'cont'}");

    /*
     * Interrupt, ring position, address and mode came across: the next frame
     * lands in the second descriptor.
     */
    g_assert_cmphex(rd(to.qts, HPC1_ENET_CTL_OFFSET) & 2, ==, 2);
    g_assert_cmphex(qtest_readb(to.qts, INT2_STATUS) & ENET_BIT, ==, ENET_BIT);
    g_assert_cmphex(seeq_rd(to.qts, RX_CMD), ==, 0x80 | 0x30);
    send_frame(&to, frame, 64);
    memcpy(second, frame, 64);
    build_frame(frame, other, 64);
    send_frame(&to, frame, 64);
    build_frame(frame, station, 64);
    frame[30] = 0x55;
    send_frame(&to, frame, 64);
    check_received(to.qts, 1, second, 64);
    check_received(to.qts, 2, frame, 64);
    g_assert_cmpuint(received_count(to.qts, 3), ==, 3);
    finish(&to);
    finish(&from);
    unlink(socket);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("seeq8003-XXXXXX", NULL);
    qtest_add_func("/seeq8003/reset-probe", test_reset_probe);
    qtest_add_func("/seeq8003/filter", test_filter);
    qtest_add_func("/seeq8003/banks", test_banks);
    qtest_add_func("/seeq8003/receive", test_receive);
    qtest_add_func("/seeq8003/overrun", test_overrun);
    qtest_add_func("/seeq8003/transmit", test_transmit);
    qtest_add_func("/seeq8003/tx-empty-loop", test_tx_empty_loop);
    qtest_add_func("/seeq8003/tx-ring-bound", test_tx_ring_bound);
    qtest_add_func("/seeq8003/tx-empty-frame", test_tx_empty_frame);
    qtest_add_func("/seeq8003/tx-empty-ring", test_tx_empty_ring);
    qtest_add_func("/seeq8003/tx-driver-ring", test_tx_driver_ring);
    qtest_add_func("/seeq8003/rx-stream", test_rx_stream);
    qtest_add_func("/seeq8003/little-endian", test_descriptor_little);
    qtest_add_func("/seeq8003/interrupt", test_interrupt);
    qtest_add_func("/seeq8003/station-address", test_station_address);
    qtest_add_func("/seeq8003/migration", test_migration);
    ret = g_test_run();
    g_autofree char *spin = g_build_filename(tmpdir, "spin.bin", NULL);
    unlink(spin);
    rmdir(tmpdir);
    g_free(tmpdir);
    return ret;
}
