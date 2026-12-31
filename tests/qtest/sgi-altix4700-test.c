/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Altix 4700 and 450 tests: the IRU's compute blades on SHub 2 nodes, its
 * base I/O blade, L1 and routers, started with a stub PROM. Only the MSR 1559
 * test executes its stub.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "hw/mips/sgi/initial-flash.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qemu/units.h"
#include "sgi-ia64-reset-walk.h"
#include "sgi-shub-test-util.h"

#define PROM_BASE 0xff400000ULL
#define SHUB2_LOCAL 0x200000000ULL
#define SHUB2_CHIP_WORD 0x0ULL
#define SHUB2_CHIP_WORD_VALUE 0x254000ULL
#define L1_TX_DATA 0x10038000ULL
#define L1_RX_DATA 0x10038100ULL
#define L1_RX_STATUS 0x10038180ULL
#define MACHINE "altix4700,topology=altix4700-iru,nodes=1"
#define PROM_SIZE (12 * MiB)
/* Cacheable memory of NASID 0 in address mode 0. */
#define NODE_RAM (3ULL << 38)
#define NODE_RAM_SIZE (2ULL * GiB)
#define NODE_RAM_LAST (NODE_RAM_SIZE - 8)
#define NOP (UINT64_C(1) << 27)
/* A node's registers and cacheable memory by NASID, in address mode 0. */
#define GLOBAL_MMR(nasid) ((uint64_t)(nasid) << 40 | 0x300000000ULL)
#define NODE_MEM(nasid) ((uint64_t)(nasid) << 40 | NODE_RAM)
#define NODE_WORD 0x10060f00ULL
#define TIO_NODE_ID 0x90060e80ULL
#define TIO_REVISION 2ULL
#define RTC_CTL 0x10060700ULL
#define RTC 0x101c0000ULL
#define SCRATCH8 0x101d0400ULL
#define HARD_RESET 0x10060780ULL

static char *tmp_dir;
static char *stub_bios;

static void assert_running(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    QDict *status = qdict_get_qdict(reply, "return");

    g_assert_cmpstr(qdict_get_str(status, "status"), ==, "running");
    qobject_unref(reply);
}

static QTestState *altix4700_start(void)
{
    return qtest_initf("-machine " MACHINE " -bios %s", stub_bios);
}

static void test_machine_is_listed(void)
{
    QTestState *qts = altix4700_start();
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-machines'}");
    QList *machines = qdict_get_qlist(reply, "return");
    bool found = false;

    for (const QListEntry *e = qlist_first(machines); e; e = qlist_next(e)) {
        found |= !g_strcmp0(qdict_get_str(qobject_to(QDict, qlist_entry_obj(e)),
                                          "name"), "altix4700");
    }
    g_assert_true(found);
    qobject_unref(reply);
    qtest_quit(qts);
}

/* The hub is a SHub 2, part 0x254, and the stub PROM is in its reset window. */
static void test_shub2_identity_and_prom(void)
{
    QTestState *qts = altix4700_start();
    uint8_t data[16];

    g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + SHUB2_CHIP_WORD), ==,
                    SHUB2_CHIP_WORD_VALUE);
    qtest_memread(qts, PROM_BASE, data, sizeof(data));
    for (unsigned i = 0; i < sizeof(data); i++) {
        g_assert_cmphex(data[i], ==, i);
    }
    assert_running(qts);
    qtest_quit(qts);
}

static void test_two_processors(void)
{
    QTestState *qts = altix4700_start();
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-cpus-fast'}");

    g_assert_cmpint(qlist_size(qdict_get_qlist(reply, "return")), ==, 2);
    qobject_unref(reply);
    qtest_quit(qts);
}

/* The IRU has exactly four routers, one compute and one base I/O blade. */
static void test_iru_children(void)
{
    QTestState *qts = altix4700_start();
    static const char *const names[] = {
        "node0", "l1", "router0", "router1", "router2", "router3",
        "tio", "tio-l1", "tiocp0", "tiocp1", "router-link0", "router-link1",
        "blade0-ni0", "blade0-ni1", "blade1-ni0", "blade1-ni1",
    };
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-list', 'arguments': "
                             "{'path': '/machine'}}");
    QList *props = qdict_get_qlist(reply, "return");
    unsigned routers = 0;

    for (const QListEntry *e = qlist_first(props); e; e = qlist_next(e)) {
        QDict *prop = qobject_to(QDict, qlist_entry_obj(e));

        routers += !g_strcmp0(qdict_get_str(prop, "type"),
                              "child<sgi-nl4-router>");
    }
    g_assert_cmpuint(routers, ==, 4);
    for (unsigned i = 0; i < ARRAY_SIZE(names); i++) {
        bool found = false;

        for (const QListEntry *e = qlist_first(props); e;
             e = qlist_next(e)) {
            found |= !g_strcmp0(qdict_get_str(
                qobject_to(QDict, qlist_entry_obj(e)), "name"), names[i]);
        }
        g_assert_true(found);
    }
    qobject_unref(reply);
    qtest_quit(qts);
}

static uint8_t reverse_byte(uint8_t v)
{
    v = (v >> 4) | (v << 4);
    v = ((v & 0xcc) >> 2) | ((v & 0x33) << 2);
    return ((v & 0xaa) >> 1) | ((v & 0x55) << 1);
}

static void put_escaped(uint8_t *wire, unsigned *n, uint8_t byte)
{
    if (byte == 0x7e || byte == 0x7d) {
        wire[(*n)++] = 0x7d;
        byte ^= 0x20;
    }
    wire[(*n)++] = byte;
}

/* HDLC-style frame with the L1's CRC, as the PROM sends it. */
static unsigned encode_frame(uint8_t *wire, const uint8_t *payload,
                             unsigned len)
{
    uint16_t crc = 0xffff;
    unsigned n = 0;

    wire[n++] = 0x7e;
    for (unsigned i = 0; i < len; i++) {
        crc ^= reverse_byte(payload[i]) << 8;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
        }
        put_escaped(wire, &n, payload[i]);
    }
    put_escaped(wire, &n, reverse_byte(crc >> 8) ^ 0xff);
    put_escaped(wire, &n, reverse_byte(crc) ^ 0xff);
    wire[n++] = 0x7e;
    return n;
}

/*
 * Send @request (a payload) through the SHub 2's word link, eight bytes to a
 * word, and check the reply payload @reply.
 */
static void l1_exchange(QTestState *qts, const uint8_t *request,
                        unsigned request_len, const uint8_t *reply,
                        unsigned reply_len)
{
    uint8_t wire[128], expect[128];
    unsigned n, expect_len;
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    n = encode_frame(wire, request, request_len);
    memset(wire + n, 0x7e, 8 - n % 8);
    for (unsigned i = 0; i < n; i += 8) {
        qtest_writeq(qts, SHUB2_LOCAL + L1_TX_DATA, ldq_le_p(wire + i));
    }
    expect_len = encode_frame(expect, reply, reply_len);
    for (unsigned i = 0; i < expect_len; i += 8) {
        uint8_t word[8];

        while (!qtest_readq(qts, SHUB2_LOCAL + L1_RX_STATUS)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        stq_le_p(word, qtest_readq(qts, SHUB2_LOCAL + L1_RX_DATA));
        g_assert_cmpmem(word, MIN(8, expect_len - i), expect + i,
                        MIN(8, expect_len - i));
        qtest_writeq(qts, SHUB2_LOCAL + L1_RX_STATUS, 0);
    }
    g_assert_cmpuint(qtest_readq(qts, SHUB2_LOCAL + L1_RX_STATUS), ==, 0);
}

/* Send request @command (no arguments) at index 5; expect two integers. */
static void l1_expect_pair(QTestState *qts, uint16_t command, uint32_t first,
                           uint32_t second)
{
    uint8_t request[] = { 5, 0x0f, 0xff, 0xf0, 0x06, command >> 8, command, 0 };
    uint8_t reply[16] = { 0x25, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

    stl_be_p(reply + 7, first);
    stl_be_p(reply + 12, second);
    l1_exchange(qts, request, sizeof(request), reply, sizeof(reply));
}

/* The word link reaches the IRU's L1: rack 1, bay 1, brick type 'c'. */
static void test_l1_word_link(void)
{
    QTestState *qts = altix4700_start();

    l1_expect_pair(qts, 0x0003, (1 << 6) | 1, 'c');
    /* Slot 1, and an IP63 blade's board code, one of four the PROM accepts. */
    l1_expect_pair(qts, 0x0013, 1, 0x200);
    /* The performance limit the PROM checks the system against. */
    l1_expect_pair(qts, 0x0017, 75000, 0);
    qtest_quit(qts);
}

/* The serial number request: status 0 and one string, a model choice. */
static void test_l1_serial_number(void)
{
    QTestState *qts = altix4700_start();
    uint8_t request[] = { 5, 0x0f, 0xff, 0xf0, 0x06, 0x00, 0x08, 0 };
    uint8_t reply[16] = { 0x25, 0, 0, 0, 0, 1, 1 };

    memcpy(reply + 7, "N0004700", 9);
    l1_exchange(qts, request, sizeof(request), reply, sizeof(reply));
    qtest_quit(qts);
}

#define SCSI_DISK \
    "-blockdev driver=null-co,node-name=d0,size=1048576 " \
    "-device scsi-hd,drive=d0,bus=scsi.0,scsi-id=1"

/* A disk goes on the base I/O blade's SAS controller by its usual bus name. */
static void test_disk_attaches(void)
{
    QTestState *qts = qtest_initf("-machine " MACHINE " -bios %s " SCSI_DISK,
                                  stub_bios);
    g_autofree char *pci = qtest_hmp(qts, "info pci");

    g_assert_nonnull(strstr(pci, "1000:0054"));
    qtest_quit(qts);
}

static unsigned count(const char *text, const char *what)
{
    unsigned n = 0;

    for (; (text = strstr(text, what)); text += strlen(what)) {
        n++;
    }
    return n;
}

/*
 * A -nic fits the base I/O blade's BCM5704: two functions of device 2, each
 * with the capabilities Linux's tg3 needs. Without one the slot is empty.
 */
static void test_nic(void)
{
    QTestState *qts = qtest_initf("-machine " MACHINE " -bios %s "
                                  "-nic user,model=bcm570x", stub_bios);
    g_autofree char *pci = qtest_hmp(qts, "info pci");
    g_autofree char *qtree = qtest_hmp(qts, "info qtree");

    g_assert_nonnull(strstr(pci, "device   2, function 0"));
    g_assert_nonnull(strstr(pci, "device   2, function 1"));
    g_assert_cmpuint(count(pci, "14e4:1648"), ==, 2);
    g_assert_cmpuint(count(qtree, "pci-x = true"), ==, 2);
    g_assert_cmpuint(count(qtree, "pm-cap = true"), ==, 2);
    g_assert_cmpuint(count(qtree, "link-change-status = true"), ==, 2);
    qtest_quit(qts);

    qts = qtest_initf("-machine " MACHINE " -bios %s", stub_bios);
    g_free(pci);
    pci = qtest_hmp(qts, "info pci");
    g_assert_cmpuint(count(pci, "14e4:"), ==, 0);
    qtest_quit(qts);
}

static void assert_nic_mac(const char *machine_opts, const char *mac)
{
    QTestState *qts = qtest_initf("-machine " MACHINE "%s -bios %s "
                                  "-nic user,model=bcm570x", machine_opts,
                                  stub_bios);
    g_autofree char *info = qtest_hmp(qts, "info network");
    g_autofree char *want = g_strdup_printf("macaddr=%s", mac);

    g_assert_nonnull(strstr(info, want));
    qtest_quit(qts);
}

/* emu-id picks the first port's address, and mac= overrides it. */
static void test_nic_address(void)
{
    assert_nic_mac("", "08:00:69:e1:00:00");
    assert_nic_mac(",emu-id=42", "08:00:69:e1:02:a0");
    assert_nic_mac(",emu-id=42,mac=08:00:69:aa:bb:cc", "08:00:69:aa:bb:cc");
}

/* The hub's identity word names the compute blade: rack 1, bay 1, slot 1. */
static void test_rack_slot_word(void)
{
    QTestState *qts = altix4700_start();

    g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + 0x10038200), ==,
                    1ULL << 35 | 1 << 26 | 1 << 20 | 0x6c);
    qtest_quit(qts);
}

static void bte_start(QTestState *qts, unsigned engine, uint64_t src,
                      uint64_t dst, uint64_t notify, uint64_t control)
{
    uint64_t base = SHUB2_LOCAL + 0x30040000 + 0x10000 * engine;

    qtest_writeq(qts, base + 0x80, src);
    qtest_writeq(qts, base + 0x100, dst);
    qtest_writeq(qts, base + 0x180, notify);
    qtest_writeq(qts, base, control);
}

/* Fill, copy and notify on each engine; a bad address sets the error bit. */
static void test_block_transfer(void)
{
    QTestState *qts = altix4700_start();
    const uint64_t busy = 1ULL << 20, fill = 1ULL << 24, note = 1ULL << 28;

    for (unsigned n = 0; n < 4; n++) {
        uint64_t csr = SHUB2_LOCAL + 0x30040000 + 0x10000 * n;
        uint64_t at = 0x100000 * (n + 1);

        qtest_memset(qts, NODE_RAM + at, 0xa5, 0x3000);
        qtest_writeq(qts, NODE_RAM + at + 0x2f80, ~(1ULL << 21));
        bte_start(qts, n, 0, at, at + 0x2f80, busy | fill | note | 2);
        g_assert_cmphex(qtest_readq(qts, csr) & (busy | (1 << 16) | 0xffff),
                        ==, 0);
        g_assert_cmphex(qtest_readq(qts, NODE_RAM + at + 0xf8), ==, 0);
        g_assert_cmphex(qtest_readq(qts, NODE_RAM + at + 0x100), ==,
                        0xa5a5a5a5a5a5a5a5ULL);
        g_assert_cmphex(qtest_readq(qts, NODE_RAM + at + 0x2f80), ==,
                        fill | note);
        /* 0x41 lines cross the model's 4 KiB chunk. */
        bte_start(qts, n, at + 0x100, at + 0x100000 * 8, 0, busy | 0x41);
        g_assert_cmphex(qtest_readq(qts, NODE_RAM + at + 0x800000 + 0x2078),
                        ==, 0xa5a5a5a5a5a5a5a5ULL);
        g_assert_cmphex(qtest_readq(qts, NODE_RAM + at + 0x800000 + 0x2080),
                        ==, 0);
        g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + 0x30020100), ==, 0);
    }
    bte_start(qts, 2, 0, 1ULL << 38, 0, busy | fill | 1);
    g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + 0x30060000) &
                    (busy | (1 << 16)), ==, 1 << 16);
    g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + 0x30020100), ==, 2 << 16);
    assert_running(qts);
    qtest_quit(qts);
}

/* The PROM's DIMM read: the L1 serves the DDR2-style record (bytes 2, 5). */
static void test_l1_dimm_record(void)
{
    QTestState *qts = altix4700_start();
    uint8_t request[8 + 20] = { 5, 0x0f, 0xff, 0xf0, 0x06, 0, 0x06, 4 };
    uint8_t reply[12 + 8] = { 0x25, 0, 0, 0, 0, 2, 0, 0, 0, 0, 248, 0x88,
                              0x80, 0x08, 0x08, 0x0d, 0x0b, 0x60, 0x48, 0x00 };
    const uint32_t args[4] = { 8, 4, 0, 8 };

    for (unsigned i = 0; i < 4; i++) {
        stl_be_p(request + 8 + i * 5 + 1, args[i]);
    }
    l1_exchange(qts, request, sizeof(request), reply, sizeof(reply));
    qtest_quit(qts);
}

/* Expect a startup failure with this stderr text; a start gets "quit". */
static void expect_startup_error(const char *machine, const char *args,
                                 const char *text)
{
    g_autofree char *cmd = g_strdup_printf("%s -machine %s -display none "
                                           "-S -monitor stdio %s",
                                           getenv("QTEST_QEMU_BINARY"),
                                           machine, args);
    static const char quit[] = "quit\n";
    g_auto(GStrv) argv = NULL;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL;
    g_autoptr(GString) err = g_string_new(NULL);
    char buf[512];
    GPid pid;
    int in_fd, err_fd, status;
    ssize_t n;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL, flags, NULL, NULL,
                                           &pid, &in_fd, NULL, &err_fd, NULL));
    /* A refused start exits first, so a short write is no failure. */
    signal(SIGPIPE, SIG_IGN);
    n = qemu_write_full(in_fd, quit, strlen(quit));
    g_assert_cmpint(n, <=, strlen(quit));
    close(in_fd);
    while ((n = read(err_fd, buf, sizeof(buf))) > 0) {
        g_string_append_len(err, buf, n);
    }
    close(err_fd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_nonnull(strstr(err->str, text));
}

/* A 4 MiB flash file holding what qemu-sgi-machine-init makes for it. */
static char *make_flash_file(const char *name)
{
    g_autofree uint8_t *flash = g_malloc(SGI_SHUB2_VARIABLE_FLASH_SIZE);
    char *path = g_build_filename(tmp_dir, name, NULL);

    sgi_shub2_initial_flash(flash);
    g_assert_true(g_file_set_contents(path, (char *)flash,
                                      SGI_SHUB2_VARIABLE_FLASH_SIZE, NULL));
    return path;
}

#define NODE0_FLASH "-blockdev driver=raw,node-name=node0-flash," \
                    "file.driver=file,file.filename=%s"

/* A bound node0-flash is the SHub 2's flash, and a program of it is kept. */
static void test_node0_flash(void)
{
    const uint64_t flash = SHUB2_LOCAL + 0xff000000ULL;
    g_autofree char *path = make_flash_file("flash.raw");
    g_autofree char *after = NULL;
    uint8_t seen[0x200];
    gsize length;
    QTestState *qts = qtest_initf("-machine " MACHINE ",node0-flash=node0-flash"
                                  " -bios %s " NODE0_FLASH, stub_bios, path);

    qtest_memread(qts, flash, seen, sizeof(seen));
    g_assert_cmpmem(seen + 0x10, 12, "IOLP\x01\0\0\0\x01\0\0\0", 12);
    g_assert_cmpstr((char *)seen + 0x101, ==, "NoACPIIO");
    g_assert_cmpstr((char *)seen + 0x110, ==, "1");
    qtest_writeb(qts, SHUB2_LOCAL + 0xf0040000ULL, 1);
    qtest_writew(qts, flash + 0x1000, 0x1234);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &after, &length, NULL));
    g_assert_cmpuint(length, ==, SGI_SHUB2_VARIABLE_FLASH_SIZE);
    g_assert_cmphex(lduw_le_p(after + 0x1000), ==, 0x1234);
    g_unlink(path);
}

/* node0-flash is the catalogue's size, and not also -drive if=pflash. */
static void test_node0_flash_refusals(void)
{
    g_autofree char *path = make_flash_file("flash-bound.raw");
    g_autofree char *drive = make_flash_file("flash-drive.raw");
    g_autofree uint8_t *data = g_malloc0(MiB);
    g_autofree char *args = g_strdup_printf(
        "-bios %s -drive if=pflash,format=raw,file=%s " NODE0_FLASH,
        stub_bios, drive, path);

    expect_startup_error("altix4700,node0-flash=node0-flash", args,
                         "node0-flash and -drive if=pflash both back");
    g_unlink(path);
    g_unlink(drive);

    /* The catalogue says 4 MiB; a short file is refused with its size. */
    g_assert_true(g_file_set_contents(path, (char *)data, MiB, NULL));
    g_free(args);
    args = g_strdup_printf("-bios %s " NODE0_FLASH, stub_bios, path);
    expect_startup_error("altix4700,node0-flash=node0-flash", args,
                         "node0-flash is 1048576 bytes");
    g_unlink(path);
}

/* -drive if=pflash is the flash too, and a program of it is kept. */
static void test_pflash_drive(void)
{
    const uint64_t flash = SHUB2_LOCAL + 0xff000000ULL;
    g_autofree char *path = make_flash_file("flash-pflash.raw");
    g_autofree char *after = NULL;
    uint8_t seen[0x20];
    gsize length;
    QTestState *qts = qtest_initf("-machine " MACHINE " -bios %s "
                                  "-drive if=pflash,format=raw,file=%s",
                                  stub_bios, path);

    qtest_memread(qts, flash, seen, sizeof(seen));
    g_assert_cmpmem(seen + 0x10, 12, "IOLP\x01\0\0\0\x01\0\0\0", 12);
    qtest_writeb(qts, SHUB2_LOCAL + 0xf0040000ULL, 1);
    qtest_writew(qts, flash + 0x1000, 0x1234);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &after, &length, NULL));
    g_assert_cmpuint(length, ==, SGI_SHUB2_VARIABLE_FLASH_SIZE);
    g_assert_cmphex(lduw_le_p(after + 0x1000), ==, 0x1234);
    g_unlink(path);
}

/* A hard reset is the machine's reset: the node clears its memory. */
static void test_hard_reset_clears_node_memory(void)
{
    QTestState *qts = altix4700_start();

    qtest_writeq(qts, NODE_RAM + 0x1000, 0x5aa5);
    qtest_writeq(qts, SHUB2_LOCAL + HARD_RESET, 1);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readq(qts, NODE_RAM + 0x1000), ==, 0);
    qtest_quit(qts);
}

/* The flash file must be the 4 MiB the PROM's variables fill. */
static void test_pflash_drive_size(void)
{
    g_autofree char *path = g_build_filename(tmp_dir, "flash-short.raw", NULL);
    g_autofree uint8_t *data = g_malloc0(MiB);
    g_autofree char *args = NULL;

    g_assert_true(g_file_set_contents(path, (char *)data, MiB, NULL));
    args = g_strdup_printf("-bios %s -drive if=pflash,format=raw,file=%s",
                           stub_bios, path);
    expect_startup_error(MACHINE, args, "the flash file is 1048576 bytes");
    g_unlink(path);
}

static int peripheral_scsi_id(QTestState *qts, const char *id)
{
    g_autofree char *path = g_strdup_printf("/machine/peripheral/%s", id);
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': 'scsi-id'}}", path);
    int scsi_id = qdict_haskey(reply, "return") ?
                  qdict_get_int(reply, "return") : -1;

    qobject_unref(reply);
    return scsi_id;
}

/* The catalogue lists targets 0 to 7; both ends take a disk. */
static void test_sas_targets(void)
{
    QTestState *qts = qtest_initf("-machine " MACHINE " -bios %s "
        "-blockdev driver=null-co,node-name=n0,size=1048576 "
        "-blockdev driver=null-co,node-name=n7,size=1048576 "
        "-device scsi-hd,id=d0,drive=n0,bus=scsi.0,scsi-id=0 "
        "-device scsi-hd,id=d7,drive=n7,bus=scsi.0,scsi-id=7", stub_bios);

    g_assert_cmpint(peripheral_scsi_id(qts, "d0"), ==, 0);
    g_assert_cmpint(peripheral_scsi_id(qts, "d7"), ==, 7);
    qtest_quit(qts);
}

/* The launcher gives every launch emu-id= and --mac as mac=. */
static void test_identity_inputs(void)
{
    QTestState *qts = qtest_init("-machine altix4700,emu-id=42,"
                                 "mac=08:00:69:e1:02:a0");
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine', 'property': 'emu-id'}}");

    g_assert_cmpint(qdict_get_int(reply, "return"), ==, 42);
    qobject_unref(reply);
    reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                      "{'path': '/machine', 'property': 'mac'}}");
    g_assert_cmpstr(qdict_get_str(reply, "return"), ==, "08:00:69:e1:02:a0");
    qobject_unref(reply);
    qtest_quit(qts);
}

static void test_refusals(void)
{
    g_autofree char *big = g_build_filename(tmp_dir, "big.bin", NULL);
    g_autofree char *args = NULL;
    g_autofree uint8_t *data = g_malloc0(13 * MiB);

    g_assert_true(g_file_set_contents(big, (char *)data, 13 * MiB, NULL));

    /* This runs outside qtest, where a bare machine is refused. */
    expect_startup_error("altix4700", "", "no boot PROM: pass -bios");
    args = g_strdup_printf("-bios %s -numa node,nodeid=0", stub_bios);
    expect_startup_error("altix4700", args,
                         "NUMA is not supported by this machine-type");
    g_free(args);
    args = g_strdup_printf("-bios %s -m 4G", stub_bios);
    expect_startup_error("altix4700", args, "altix4700: the machine requires "
                         "exactly 2 GiB RAM");
    g_free(args);
    args = g_strdup_printf("-bios %s -smp 3", stub_bios);
    expect_startup_error("altix4700", args, "Invalid SMP CPUs 3");
    g_free(args);
    args = g_strdup_printf("-bios %s -smp 1", stub_bios);
    expect_startup_error("altix4700", args, "Invalid SMP CPUs 1");
    g_free(args);
    args = g_strdup_printf("-bios %s", stub_bios);
    expect_startup_error("altix4700,nodes=2", args,
                         "altix4700 takes 1 node board, not 2");
    expect_startup_error("altix4700,topology=altix4700-bx", args,
                         "topology 'altix4700-bx' is not supported");
    expect_startup_error("altix4700,emu-id=4096", args,
                         "emu-id must be 0 to 4095");
    g_free(args);
    args = g_strdup_printf("-bios %s -nic user,model=bcm570x,"
                           "mac=52:54:00:12:34:56", stub_bios);
    expect_startup_error("altix4700", args,
                         "conflicts with the machine's address");
    g_free(args);
    args = g_strdup_printf("-bios %s", big);
    expect_startup_error("altix4700", args, "-bios is at most a 12 MiB");
    g_unlink(big);
}

/*
 * A machine reset enters the L1 of each chip, then the SHub 2, then the four
 * routers, and holds each processor once.
 */
static void test_reset_order(void)
{
    g_autofree char *args = g_strdup_printf("-machine " MACHINE " -bios %s",
                                            stub_bios);
    ResetWalk w;

    reset_walk_run(args, &w);
    /* The hub's, the TIO's and each router's. */
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-l1-sn2"), ==, 6);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-l1-sn2", 0), ==, 0);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-shub2", 0), >, 0);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-nl4-router"), ==, 4);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-nl4-router", 0), >,
                     reset_walk_at(w.enter, "sgi-shub2", 0));
    g_assert_cmpuint(reset_walk_count(w.enter, "*-ia64-cpu"), ==, 2);
    g_assert_cmpuint(w.cpu_holds, ==, 2);
    g_assert_cmpuint(w.cpu_held, ==, 2);
    g_assert_cmpuint(w.cpu_resets, ==, 2);
    g_ptr_array_free(w.enter, TRUE);
}

static QTestState *altix450_start(unsigned nodes)
{
    return qtest_initf("-machine altix450,nodes=%u -smp %u -m %uG -bios %s",
                       nodes, 2 * nodes, 2 * nodes, stub_bios);
}

/*
 * No node memory survives a reset, to its last word. The firmware is inferred
 * to need that: its second run hangs without it (same-tree A/B, not read from
 * the firmware).
 */
static void test_reset_clears_node_memory(void)
{
    QTestState *qts = altix4700_start();

    qtest_writeq(qts, NODE_RAM + 0x40, 0xa1a1a1a1a1a1a1a1ULL);
    qtest_writeq(qts, NODE_RAM + 0x4000, 0xb2b2b2b2b2b2b2b2ULL);
    qtest_writeq(qts, NODE_RAM + NODE_RAM_LAST, 0xd4d4d4d4d4d4d4d4ULL);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, NODE_RAM + 0x40), ==, 0);
    g_assert_cmphex(qtest_readq(qts, NODE_RAM + 0x4000), ==, 0);
    g_assert_cmphex(qtest_readq(qts, NODE_RAM + NODE_RAM_LAST), ==, 0);
    qtest_quit(qts);
}

/*
 * A vector write from node 0 to the blade in @slot. Its NI0 is on the left
 * router's port 6 - @slot, which the route's first nibble names.
 */
static void vector_write(QTestState *qts, unsigned slot, uint64_t reg,
                         uint64_t value)
{
    qtest_writeq(qts, SHUB2_LOCAL + 0x10067000, value);
    qtest_writeq(qts, SHUB2_LOCAL + 0x10067100, 6 - slot);
    qtest_writeq(qts, SHUB2_LOCAL + 0x10067080, 1ULL << 62 | reg | 1);
    g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + 0x10074100) >> 63, ==, 1);
}

/*
 * Number the blades as the PROM does: the compute blades 0, 2, 4 and 6 and
 * the base I/O blade 1. All reset to NASID 0, which then names none of them.
 */
static void altix450_set_nasids(QTestState *qts, unsigned nodes)
{
    vector_write(qts, 0, TIO_NODE_ID, 1ULL << 32 | TIO_REVISION << 28);
    for (unsigned i = 1; i < nodes; i++) {
        vector_write(qts, i + 1, NODE_WORD, 2ULL * i << 32);
    }
}

/*
 * Pin 0 of the base I/O blade's first bridge (the TIO is NASID 1) stores
 * @vector at the TIO's slot 0 trigger, which @target and @enable set up.
 */
static void route_interrupt(QTestState *qts, uint64_t target, unsigned vector,
                            bool enable)
{
    const uint64_t widget = 1ULL << 40, regs = widget | 1ULL << 38;

    qtest_writeq(qts, regs + 0x90001080ULL, target);
    qtest_writeq(qts, regs + 0x90001800ULL, enable);
    qtest_writeq(qts, widget + 0x130, (uint64_t)vector << 56 |
                 (regs + 0x90001000ULL));
    qtest_writeq(qts, widget + 0x180, 1);
}

/* The bridge's interrupt reaches the processor the slot's target names. */
static void test_io_blade_interrupt_reaches_processor(void)
{
    QTestState *qts = altix450_start(2);

    altix450_set_nasids(qts, 2);
    /* NASID 0, processor id 0x80 (the second processor), type 0. */
    route_interrupt(qts, 0x80ULL << 4, 0x3c, true);
    wait_vector(qts, 1, 0x3c);
    g_assert_false(irr_has(qts, 0, 0x3c));
    qtest_quit(qts);
}

static void card_set(QTestState *qts, const char *prop, uint64_t value)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine/peripheral/card', "
                             "'property': %s, 'value': %" PRIu64 "}}",
                             prop, value);
}

/*
 * A card's 8-byte DMA store at a SHub 2 slot trigger takes its vector from
 * data bits 7:0. The card's pattern is seed + i for byte i: 0x3c in byte 0 and
 * 0x43 in byte 7, where a trigger that read bits 63:56 would look.
 */
static void test_io_blade_dma_store_is_a_trigger(void)
{
    const uint64_t widget = 1ULL << 40, regs = widget | 1ULL << 38;
    const uint64_t cfg = widget + 0x20000 + 0x1000 * 5;
    QTestState *qts = qtest_initf("-machine altix450,nodes=2 -smp 4 -m 4G "
                                  "-bios %s -device sgi-bridge-dma-test,"
                                  "id=card,bus=tiocp0-pci,addr=5", stub_bios);

    altix450_set_nasids(qts, 2);
    qtest_writeq(qts, regs + 0x90001080ULL, 0x80ULL << 4);
    qtest_writeq(qts, regs + 0x90001800ULL, 1);
    qtest_writel(qts, cfg + 0x10, 0x200000);
    qtest_writew(qts, cfg + 0x04, 7);
    card_set(qts, "test-address", 1ULL << 60 | (regs + 0x90001000ULL));
    card_set(qts, "test-length", 8);
    card_set(qts, "test-seed", 0x3c);
    card_set(qts, "test-command", 1);
    wait_vector(qts, 1, 0x3c);
    g_assert_false(irr_has(qts, 1, 0x43));
    qtest_quit(qts);
}

/* Route one interrupt with the unimp log in a file; return that log. */
static char *route_interrupt_log(const char *name, uint64_t target,
                                 bool enable)
{
    g_autofree char *log = g_build_filename(tmp_dir, name, NULL);
    QTestState *qts = qtest_initf("-machine altix450,nodes=2 -smp 4 -m 4G "
                                  "-bios %s -d unimp -D %s", stub_bios, log);
    char *text = NULL;

    altix450_set_nasids(qts, 2);
    route_interrupt(qts, target, 0x3c, enable);
    g_assert_false(irr_has(qts, 1, 0x3c));
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_unlink(log);
    return text;
}

/* A slot that is not enabled, or a target type other than 0, raises nothing. */
static void test_io_blade_interrupt_refused(void)
{
    g_autofree char *disabled = route_interrupt_log("enable.log",
                                                    0x80ULL << 4, false);
    g_autofree char *typed = route_interrupt_log("type.log",
                                                 0x80ULL << 4 | 1, true);

    g_assert_nonnull(strstr(disabled, "the slot is not enabled"));
    g_assert_nonnull(strstr(typed, "only type 0"));
}

/* Every compute blade's memory is cleared, not only the first's. */
static void test_altix450_reset_clears_node_memory(void)
{
    QTestState *qts = altix450_start(2);

    altix450_set_nasids(qts, 2);
    qtest_writeq(qts, NODE_MEM(0) + 0x40, 0xa1a1a1a1a1a1a1a1ULL);
    qtest_writeq(qts, NODE_MEM(2) + 0x40, 0xc3c3c3c3c3c3c3c3ULL);
    qtest_writeq(qts, NODE_MEM(2) + NODE_RAM_LAST, 0xd4d4d4d4d4d4d4d4ULL);
    qtest_system_reset(qts);
    altix450_set_nasids(qts, 2);
    g_assert_cmphex(qtest_readq(qts, NODE_MEM(0) + 0x40), ==, 0);
    g_assert_cmphex(qtest_readq(qts, NODE_MEM(2) + 0x40), ==, 0);
    g_assert_cmphex(qtest_readq(qts, NODE_MEM(2) + NODE_RAM_LAST), ==, 0);
    qtest_quit(qts);
}

/* Four compute blades in slots 1 to 4 on two routers that are not joined. */
static void test_altix450_iru(void)
{
    QTestState *qts = altix450_start(4);
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-cpus-fast'}");
    g_autofree char *tree = NULL;

    g_assert_cmpint(qlist_size(qdict_get_qlist(reply, "return")), ==, 8);
    qobject_unref(reply);
    tree = qtest_hmp(qts, "info qom-tree");
    g_assert_cmpuint(count(tree, "(sgi-nl4-router)"), ==, 2);
    g_assert_cmpuint(count(tree, "(sgi-sn2-node)"), ==, 4);
    g_assert_cmpuint(count(tree, "(sgi-tio)"), ==, 1);
    g_assert_cmpuint(count(tree, "/router-link"), ==, 0);
    altix450_set_nasids(qts, 4);
    for (unsigned i = 0; i < 4; i++) {
        /* The identity word: rack 1, bay 1, partition 0, the blade's slot. */
        g_assert_cmphex(qtest_readq(qts, GLOBAL_MMR(2 * i) + 0x10038200), ==,
                        (i + 1ULL) << 35 | 1 << 26 | 1 << 20 | 0x6c);
    }
    qtest_quit(qts);
}

/* Any node reads and writes another's registers and memory, NASID 0's too. */
static void test_altix450_remote_access(void)
{
    QTestState *qts = altix450_start(4);

    altix450_set_nasids(qts, 4);
    for (unsigned i = 0; i < 4; i++) {
        qtest_writeq(qts, GLOBAL_MMR(2 * i) + SCRATCH8, 0x1000 + i);
        qtest_writeq(qts, NODE_MEM(2 * i) + 0x4000, 0x2000 + i);
    }
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readq(qts, GLOBAL_MMR(2 * i) + SCRATCH8), ==,
                        0x1000 + i);
        g_assert_cmphex(qtest_readq(qts, NODE_MEM(2 * i) + 0x4000), ==,
                        0x2000 + i);
    }
    /* Node 0 moves to NASID 8 and node 1 takes NASID 0 in its place. */
    qtest_writeq(qts, SHUB2_LOCAL + NODE_WORD, 8ULL << 32);
    qtest_writeq(qts, GLOBAL_MMR(2) + NODE_WORD, 0);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_MMR(0) + SCRATCH8), ==, 0x1001);
    qtest_writeq(qts, GLOBAL_MMR(0) + SCRATCH8, 0x3000);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_MMR(0) + SCRATCH8), ==, 0x3000);
    g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + SCRATCH8), ==, 0x1000);
    g_assert_cmphex(qtest_readq(qts, NODE_MEM(0) + 0x4000), ==, 0x2001);
    qtest_quit(qts);
}

/*
 * The PROM's clock start: slaves to source 0, one count in every counter,
 * then the master's enable. Every counter then reads the master's.
 */
static void test_altix450_slave_clock(void)
{
    QTestState *qts = altix450_start(4);
    const uint64_t start = 0x29b90546;

    altix450_set_nasids(qts, 4);
    for (unsigned i = 1; i < 4; i++) {
        qtest_writeq(qts, GLOBAL_MMR(2 * i) + RTC_CTL, 0x100000040);
        qtest_writeq(qts, GLOBAL_MMR(2 * i) + RTC_CTL, 0x40);
    }
    qtest_writeq(qts, GLOBAL_MMR(0) + RTC_CTL, 0x100000040);
    for (unsigned i = 0; i < 4; i++) {
        qtest_writeq(qts, GLOBAL_MMR(2 * i) + RTC, start);
    }
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_MMR(6) + RTC), ==, start);
    qtest_writeq(qts, GLOBAL_MMR(0) + RTC_CTL, 0x100000041);
    qtest_clock_step(qts, 5000);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readq(qts, GLOBAL_MMR(2 * i) + RTC), ==,
                        start + 100);
    }
    qtest_quit(qts);
}

/* Each size starts from its nodes, processors, population or topology. */
static void test_altix450_sizes(void)
{
    for (unsigned n = 1; n <= 4; n++) {
        /* "2" for one blade to "2:2:2:2" for four. */
        g_autofree char *population = g_strndup("2:2:2:2", 2 * n - 1);
        g_autofree char *options = g_strdup_printf(
            "altix450,nodes=%u|altix450,nodes=%u -smp %u|altix450 -smp %u|"
            "altix450,topology=altix450-iru,nodes=%u|altix450,population=%s|"
            "altix450,processor=madison-1600-3m,nodes=%u",
            n, n, 2 * n, 2 * n, n, population, n);
        g_auto(GStrv) selections = g_strsplit(options, "|", 0);

        for (char **s = selections; *s; s++) {
            QTestState *qts = qtest_initf("-machine %s -m %uG", *s, 2 * n);
            g_autofree char *tree = qtest_hmp(qts, "info qom-tree");

            g_assert_cmpuint(count(tree, "(sgi-sn2-node)"), ==, n);
            qtest_quit(qts);
        }
    }
}

static void test_altix450_refusals(void)
{
    g_autofree char *args = g_strdup_printf("-bios %s", stub_bios);

    expect_startup_error("altix450,nodes=5", args,
                         "altix450 takes 1, 2, 3 or 4 node boards, not 5");
    expect_startup_error("altix450,nodes=0", args,
                         "nodes must be at least 1");
    expect_startup_error("altix450,population=1:1", args,
                         "altix450 takes no population '1:1'");
    expect_startup_error("altix450,processor=madison-1500-4m", args,
                         "altix450 takes no processor 'madison-1500-4m'");
    expect_startup_error("altix450,processor=montecito-9050", args,
                         "altix450 takes no processor 'montecito-9050'");
    g_free(args);
    args = g_strdup_printf("-bios %s -smp 8", stub_bios);
    expect_startup_error("altix450,nodes=2", args,
                         "altix450 takes 4 processors, not 8");
    g_free(args);
    args = g_strdup_printf("-bios %s -smp 4", stub_bios);
    expect_startup_error("altix450,nodes=2", args,
                         "altix450: the machine requires exactly 4 GiB RAM");
}

/* The 4700 lists the Montecito types, and -cpu or processor= selects one. */
static void test_montecito_processors(void)
{
    static const char *const types[] = { "montecito-9050", "montvale-9140n" };
    g_autoptr(GString) ids = g_string_new(NULL);
    QTestState *qts = altix4700_start();
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-sgi-machines'}");
    QList *machines = qdict_get_qlist(qdict_get_qdict(reply, "return"),
                                      "machines");

    for (const QListEntry *m = qlist_first(machines); m; m = qlist_next(m)) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(m));

        if (g_str_equal(qdict_get_str(machine, "name"), "altix4700")) {
            for (const QListEntry *p = qlist_first(
                     qdict_get_qlist(machine, "processors"));
                 p; p = qlist_next(p)) {
                g_string_append_printf(ids, "%s ", qdict_get_str(
                    qobject_to(QDict, qlist_entry_obj(p)), "id"));
            }
        }
    }
    g_assert_cmpstr(ids->str, ==,
                    "madison-1600-3m montecito-9050 montvale-9140n ");
    qobject_unref(reply);
    qtest_quit(qts);

    for (unsigned i = 0; i < G_N_ELEMENTS(types); i++) {
        g_autofree char *cpu = g_strdup_printf("(%s-ia64-cpu)", types[i]);

        for (unsigned by = 0; by < 2; by++) {
            g_autofree char *tree = NULL;

            qts = by ? qtest_initf("-machine " MACHINE ",processor=%s -bios %s",
                                   types[i], stub_bios) :
                       qtest_initf("-machine " MACHINE " -cpu %s -bios %s",
                                   types[i], stub_bios);
            tree = qtest_hmp(qts, "info qom-tree");
            g_assert_cmpuint(count(tree, cpu), ==, 2);
            qtest_quit(qts);
        }
    }
}

static void put_bundle(uint8_t *at, unsigned template, uint64_t a, uint64_t b,
                       uint64_t c)
{
    stq_le_p(at, template | (a << 5) | (b << 46));
    stq_le_p(at + 8, (b >> 18) | (c << 23));
}

static uint64_t adds(unsigned dest, unsigned imm)
{
    return (UINT64_C(8) << 37) | (UINT64_C(2) << 34) |
           ((uint64_t)((imm >> 7) & 0x3f) << 27) |
           ((uint64_t)(imm & 0x7f) << 13) | (dest << 6);
}

static uint64_t from_msr(unsigned dest, unsigned index)
{
    return (UINT64_C(1) << 37) | (UINT64_C(0x16) << 27) |
           ((uint64_t)index << 20) | (dest << 6);
}

/* The value of MSR 1559 that processor @cpu read, from the trace it wrote. */
static uint64_t traced_msr1559(const char *trace, unsigned cpu)
{
    g_autofree char *key = g_strdup_printf("cpu=%u index=1559 value=0x", cpu);
    const char *at = strstr(trace, key);

    g_assert_nonnull(at);
    return g_ascii_strtoull(at + strlen(key), NULL, 16);
}

/*
 * Both processors read MSR 1559 at reset; the firmware takes the slice from
 * bits 21:19, so those differ while the ratio bits 26:22 match.
 */
static void test_processors_read_different_msr1559_agents(void)
{
    g_autofree uint8_t *data = g_malloc0(PROM_SIZE);
    g_autofree char *image = g_build_filename(tmp_dir, "msr1559.bin", NULL);
    g_autofree char *path = g_build_filename(tmp_dir, "msr1559.trace", NULL);
    g_autofree char *trace = NULL;
    uint8_t *entry = data + PROM_SIZE - 0x50;       /* the reset ip */
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    uint64_t v[2];
    QTestState *qts;

    /* r9 = 1559, read MSR r9 into r12, then spin on a branch to itself. */
    put_bundle(entry, 1, adds(9, 1559), NOP, NOP);
    put_bundle(entry + 16, 1, from_msr(12, 9), NOP, NOP);
    put_bundle(entry + 32, 0x11, NOP, NOP, UINT64_C(4) << 37);
    g_assert_true(g_file_set_contents(image, (char *)data, PROM_SIZE, NULL));
    qts = qtest_initf("-machine " MACHINE " -bios %s -accel tcg -S "
                      "-trace enable=ia64_msr_estimated_completion,file=%s",
                      image, path);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    while (g_get_monotonic_time() < deadline) {
        if (g_file_get_contents(path, &trace, NULL, NULL) &&
            strstr(trace, "cpu=0 index=1559") &&
            strstr(trace, "cpu=1 index=1559")) {
            break;
        }
        g_clear_pointer(&trace, g_free);
        g_usleep(1000);
    }
    qtest_quit(qts);
    unlink(path);
    unlink(image);
    g_assert_nonnull(trace);
    for (unsigned i = 0; i < 2; i++) {
        v[i] = traced_msr1559(trace, i);
    }
    g_assert_cmphex((v[0] >> 19) & 7, ==, 0);
    g_assert_cmphex((v[1] >> 19) & 7, ==, 2);
    g_assert_cmphex(v[0] >> 22 & 0x1f, ==, v[1] >> 22 & 0x1f);
}

int main(int argc, char **argv)
{
    g_autofree char *directory = NULL;
    uint8_t stub[4096];
    int ret;

    g_test_init(&argc, &argv, NULL);
    directory = g_dir_make_tmp("sgi-altix4700-test-XXXXXX", NULL);
    g_assert_nonnull(directory);
    tmp_dir = directory;
    for (unsigned i = 0; i < sizeof(stub); i++) {
        stub[i] = i;
    }
    stub_bios = g_build_filename(tmp_dir, "stub.bin", NULL);
    g_assert_true(g_file_set_contents(stub_bios, (char *)stub, sizeof(stub),
                                      NULL));

    qtest_add_func("/sgi-altix4700/machine-is-listed", test_machine_is_listed);
    qtest_add_func("/sgi-altix4700/shub2/identity-and-prom",
                   test_shub2_identity_and_prom);
    qtest_add_func("/sgi-altix4700/two-processors", test_two_processors);
    qtest_add_func("/sgi-altix4700/iru-children", test_iru_children);
    qtest_add_func("/sgi-altix4700/l1/word-link", test_l1_word_link);
    qtest_add_func("/sgi-altix4700/l1/serial-number", test_l1_serial_number);
    qtest_add_func("/sgi-altix4700/disk-attaches", test_disk_attaches);
    qtest_add_func("/sgi-altix4700/nic", test_nic);
    qtest_add_func("/sgi-altix4700/nic-address", test_nic_address);
    qtest_add_func("/sgi-altix4700/rack-slot-word", test_rack_slot_word);
    qtest_add_func("/sgi-altix4700/block-transfer", test_block_transfer);
    qtest_add_func("/sgi-altix4700/l1/dimm-record", test_l1_dimm_record);
    qtest_add_func("/sgi-altix4700/identity-inputs", test_identity_inputs);
    qtest_add_func("/sgi-altix4700/node0-flash", test_node0_flash);
    qtest_add_func("/sgi-altix4700/node0-flash-refusals",
                   test_node0_flash_refusals);
    qtest_add_func("/sgi-altix4700/pflash-drive", test_pflash_drive);
    qtest_add_func("/sgi-altix4700/pflash-drive-size", test_pflash_drive_size);
    qtest_add_func("/sgi-altix4700/hard-reset-clears-node-memory",
                   test_hard_reset_clears_node_memory);
    qtest_add_func("/sgi-altix4700/sas-targets", test_sas_targets);
    qtest_add_func("/sgi-altix4700/refusals", test_refusals);
    qtest_add_func("/sgi-altix4700/reset-order", test_reset_order);
    qtest_add_func("/sgi-altix4700/reset-clears-node-memory",
                   test_reset_clears_node_memory);
    qtest_add_func("/sgi-altix4700/montecito-processors",
                   test_montecito_processors);
    qtest_add_func("/sgi-altix4700/processors-read-different-msr1559-agents",
                   test_processors_read_different_msr1559_agents);
    qtest_add_func("/sgi-altix450/io-blade/interrupt-reaches-processor",
                   test_io_blade_interrupt_reaches_processor);
    qtest_add_func("/sgi-altix450/io-blade/dma-store-is-a-trigger",
                   test_io_blade_dma_store_is_a_trigger);
    qtest_add_func("/sgi-altix450/io-blade/interrupt-refused",
                   test_io_blade_interrupt_refused);
    qtest_add_func("/sgi-altix450/iru", test_altix450_iru);
    qtest_add_func("/sgi-altix450/reset-clears-node-memory",
                   test_altix450_reset_clears_node_memory);
    qtest_add_func("/sgi-altix450/remote-access", test_altix450_remote_access);
    qtest_add_func("/sgi-altix450/slave-clock", test_altix450_slave_clock);
    qtest_add_func("/sgi-altix450/sizes", test_altix450_sizes);
    qtest_add_func("/sgi-altix450/refusals", test_altix450_refusals);
    ret = g_test_run();
    g_unlink(stub_bios);
    g_free(stub_bios);
    rmdir(directory);
    return ret;
}
