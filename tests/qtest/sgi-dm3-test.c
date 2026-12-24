/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * DMediaPro DM3 XIO video board on the Tezro and Onyx 350: recognition,
 * identity, placement and the interrupt path. Each check cites a section of
 * docs/system/mips/sgi/hardware/dm3.rst, which is where its expectation
 * comes from. octane-xt-digvid-test.c covers the shared register file.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qstring.h"
#include "sgi-launch.h"
#include "sgi-test.h"

#define PIC_WIDGET(w)   (SPACE_IO + (uint64_t)(w) * 0x1000000)

/* Window offsets ("Window map"). */
#define XG_ID           0x04
#define XG_CONTROL      0x24
#define XG_DEST_UPPER   0x34
#define XG_DEST_LOWER   0x3c
#define XG_VECTORS      0x5c
#define XG_CONFIG       0x64
#define XG_ERROR        0x6c
#define XG_WATER        0x74
#define XG_NIC          0x9c
#define XG_NIC_PROM     0x98
#define MAP(i)          (0x100000 + 4 * (i))
#define GIF_CTL_OUT     0x800014
#define GIF_START_OUT   0x80001c
#define GIF_PROM_STORE  0x800024
#define GIF_RING_OUT    0x800074
#define GIF_UST         0x80008c

/* The IP53 PIC fabric's Crossbow link registers for widget w. */
#define LINK_STATUS(w)  (0x100 + ((w) - 8) * 0x40 + 0x10 + 4)
#define LINK_AUX(w)     (0x100 + ((w) - 8) * 0x40 + 0x38 + 4)
#define LINK_ALIVE      (1u << 31)
#define LINK_PRESENT    (1u << 5)

/* The Bedrock's pending-interrupt register and the address that sets it. */
#define PI_PENDING      (SPACE_IO + 0x01800098)
#define PI_INT_ADDRESS  0x01800090

typedef struct Board {
    const char *name;
    const char *machine;
    const char *cpu;
    unsigned widget;
    /* The crossbar widget the host's interrupts go to. */
    unsigned host;
    /* The board assembly the machine fits. */
    const char *part;
    const char *revision;
} Board;

static const Board tezro = {
    "tezro", "tezro,topology=tezro-ip53,nvram0=sgi-ds1742-data-io9,"
    "nvram0-clock=sgi-ds1742-clock-io9",
    "-cpu R16000,reset-mode=0x009bad85 -smp 4 -m 4G", 13, 10,
    "030-1927-003", "B",
};

static const Board onyx350 = {
    "onyx350", "onyx350,topology=onyx350-ip53,nvram0=sgi-ds1742-data-io9,"
    "nvram0-clock=sgi-ds1742-clock-io9",
    "-cpu R16000,reset-mode=0x009caf85 -smp 4 -m 8G", 12, 11,
    "030-1927-004", "A",
};

static char *prom_path;
static char *flash_path;
static char *data_path;
static char *clock_path;

static char *temporary(const char *name, gsize size, uint8_t fill)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc(size);
    char *path = NULL;
    int fd = g_file_open_tmp(name, &path, &error);

    g_assert_no_error(error);
    memset(image, fill, size);
    g_assert_cmpint(write(fd, image, size), ==, (ssize_t)size);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static char *storage(void)
{
    return g_strdup_printf("-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                           "format=raw -drive if=none,"
                           "id=sgi-ds1742-clock-io9,file=%s,format=raw",
                           data_path, clock_path);
}

static QTestState *start(const Board *b, const char *more)
{
    g_autofree char *drives = storage();

    return qtest_initf("-M %s -display none -S %s -bios %s %s %s", b->machine,
                       b->cpu, prom_path, drives, more);
}

static uint32_t rd(QTestState *qts, const Board *b, uint32_t off)
{
    return qtest_readl(qts, PIC_WIDGET(b->widget) + off);
}

static void wr(QTestState *qts, const Board *b, uint32_t off, uint32_t value)
{
    qtest_writel(qts, PIC_WIDGET(b->widget) + off, value);
}

static char *qom_str(QTestState *qts, const char *path, const char *property)
{
    QDict *reply = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                             "{'path':%s,'property':%s}}", path, property);
    char *text = NULL;

    if (qdict_haskey(reply, "return")) {
        text = g_strdup(qdict_get_str(reply, "return"));
    }
    qobject_unref(reply);
    return text;
}

static char *board_path(const Board *b)
{
    return g_strdup_printf("/machine/module0/widget-%u", b->widget);
}

static QTestState *start_with_board(const Board *b)
{
    g_autofree char *device = g_strdup_printf("-device sgi-dm3,slot=widget-%u",
                                              b->widget);

    return start(b, device);
}

/* The one-wire master's slots: the Bridge's layout, as the DM2 page. */
static bool nic_slot(QTestState *qts, const Board *b, uint32_t reg,
                     unsigned pulse, unsigned sample)
{
    uint32_t v;

    wr(qts, b, reg, (pulse << 10) | (sample << 2));
    v = rd(qts, b, reg);
    g_assert_cmphex(v & 2, ==, 2);
    return v & 1;
}

static void nic_write_byte(QTestState *qts, const Board *b, uint32_t reg,
                           uint8_t byte)
{
    for (unsigned i = 0; i < 8; i++) {
        if ((byte >> i) & 1) {
            nic_slot(qts, b, reg, 6, 13);
        } else {
            nic_slot(qts, b, reg, 80, 30);
        }
    }
}

static uint8_t nic_read_byte(QTestState *qts, const Board *b, uint32_t reg)
{
    uint8_t byte = 0;

    for (unsigned i = 0; i < 8; i++) {
        byte |= nic_slot(qts, b, reg, 6, 13) << i;
    }
    return byte;
}

/* Skip ROM, Read Memory at 0: the first 64 bytes of the identity record. */
static void nic_record(QTestState *qts, const Board *b, uint8_t rec[64])
{
    g_assert_false(nic_slot(qts, b, XG_NIC, 520, 65));
    nic_write_byte(qts, b, XG_NIC, 0xcc);
    nic_write_byte(qts, b, XG_NIC, 0xf0);
    nic_write_byte(qts, b, XG_NIC, 0x00);
    nic_write_byte(qts, b, XG_NIC, 0x00);
    for (unsigned i = 0; i < 64; i++) {
        rec[i] = nic_read_byte(qts, b, XG_NIC);
    }
}

static uint8_t crc8(const uint8_t *data, unsigned len)
{
    uint8_t crc = 0;

    for (unsigned i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x8c : crc >> 1;
        }
    }
    return crc;
}

/*
 * "Identity": the PROM drives the word at 0x98 with 32-bit accesses and polls
 * it for done without a limit. 0x98 and 0x9c are modelled as one register, an
 * approximation.
 */
static void test_prom_onewire(const void *data)
{
    const Board *b = data;
    QTestState *qts = start_with_board(b);
    uint8_t rom[8];

    /* Done is set after a store and a presence pulse reads as 0. */
    wr(qts, b, XG_NIC_PROM, (520 << 10) | (65 << 2));
    g_assert_cmphex(rd(qts, b, XG_NIC_PROM) & 3, ==, 2);
    g_assert_cmphex(rd(qts, b, XG_NIC) & 3, ==, 2);
    /* Read ROM: a family code, a serial and a CRC-8 over all eight bytes. */
    g_assert_false(nic_slot(qts, b, XG_NIC_PROM, 520, 65));
    nic_write_byte(qts, b, XG_NIC_PROM, 0x33);
    for (unsigned i = 0; i < sizeof(rom); i++) {
        rom[i] = nic_read_byte(qts, b, XG_NIC_PROM);
    }
    g_assert_cmphex(rom[0], !=, 0);
    g_assert_cmphex(crc8(rom, sizeof(rom)), ==, 0);
    qtest_quit(qts);
}

/* "Recognition by the PROM and the kernel", and what attach touches. */
static void test_recognition(const void *data)
{
    const Board *b = data;
    QTestState *qts = start_with_board(b);
    g_autofree char *path = board_path(b);
    g_autofree char *type = qom_str(qts, path, "type");
    uint32_t id;

    g_assert_cmpstr(type, ==, "sgi-dm3");
    /* "Identity": part 0xc102, manufacturer 682, in the standard word. */
    id = rd(qts, b, XG_ID);
    g_assert_cmphex((id >> 12) & 0xffff, ==, 0xc102);
    g_assert_cmpuint((id >> 1) & 0x7ff, ==, 682);
    /* The PROM's graphics test reads 0 here; a DM3 reads 1. */
    g_assert_cmphex(rd(qts, b, XG_CONFIG) & 7, ==, 1);
    /* Attach reads the cause word and complains if it is not 0. */
    g_assert_cmphex(rd(qts, b, XG_ERROR), ==, 0);
    /* The PROM stores the widget number and bits 13:12 in the control word. */
    wr(qts, b, XG_CONTROL, 0x3000 | b->widget);
    g_assert_cmphex(rd(qts, b, XG_CONTROL) & 0x300f, ==, 0x3000 | b->widget);
    /* Attach invalidates map RAM entry by entry with word stores. */
    wr(qts, b, MAP(0), 0x10000000);
    wr(qts, b, MAP(0x7fff), 0x10000000);
    g_assert_cmphex(rd(qts, b, MAP(0)), ==, 0x10000000);
    g_assert_cmphex(rd(qts, b, MAP(0x7fff)), ==, 0x10000000);
    /* The watermark's bits 31:28 are forced to zero. */
    wr(qts, b, XG_WATER, 0xffffffff);
    g_assert_cmphex(rd(qts, b, XG_WATER), ==, 0x0fffffff);
    qtest_quit(qts);
}

/* "Placement": the port shows the widget present and alive across a reset. */
static void test_link(const void *data)
{
    const Board *b = data;
    QTestState *qts = start(b, "");

    g_assert_cmphex(qtest_readl(qts, SPACE_IO + LINK_AUX(b->widget)) &
                    LINK_PRESENT, ==, 0);
    qtest_quit(qts);

    qts = start_with_board(b);
    for (int reset = 0; reset < 2; reset++) {
        if (reset) {
            qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
        }
        g_assert_cmphex(qtest_readl(qts, SPACE_IO + LINK_AUX(b->widget)) &
                        LINK_PRESENT, ==, LINK_PRESENT);
        g_assert_cmphex(qtest_readl(qts, SPACE_IO + LINK_STATUS(b->widget)) &
                        LINK_ALIVE, ==, LINK_ALIVE);
        g_assert_cmphex((rd(qts, b, XG_ID) >> 12) & 0xffff, ==, 0xc102);
    }
    qtest_quit(qts);
}

/* "Identity": the driver requires "Name:XT-DIGVID" in the one-wire text. */
static void check_identity(const Board *b, const char *extra,
                           const char *part, const char *revision)
{
    g_autofree char *device = g_strdup_printf(
        "-device sgi-dm3,slot=widget-%u%s", b->widget, extra);
    QTestState *qts = start(b, device);
    uint8_t rec[64];

    nic_record(qts, b, rec);
    g_assert_cmpmem(rec + 48, 9, "XT-DIGVID", 9);
    g_assert_cmpmem(rec + 21, 9, part, 9);
    g_assert_cmpmem(rec + 35, 3, part + 9, 3);
    g_assert_cmpmem(rec + 38, 1, revision, 1);
    qtest_quit(qts);
}

/*
 * The machine's assembly is the default, an explicit board-part wins, and
 * any part but 030-1927-004 gets revision B.
 */
static void test_identity(const void *data)
{
    const Board *b = data;

    check_identity(b, "", b->part, b->revision);
    check_identity(b, ",board-part=030-1927-003", "030-1927-003", "B");
    check_identity(b, ",board-part=030-1927-004", "030-1927-004", "A");
}

/* "Interrupts": a map RAM error sends its vector to the programmed target. */
static void test_error_interrupt(const void *data)
{
    const Board *b = data;
    QTestState *qts = start_with_board(b);
    g_autofree char *path = board_path(b);
    const unsigned vector = 7;

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,'property':"
        "'x-test-gif-loaded','value':true}}", path);
    /* The interrupt destination: widget, then address bits 47:32 and 31:0. */
    wr(qts, b, XG_DEST_UPPER, (b->host << 16) | 0x8000);
    wr(qts, b, XG_DEST_LOWER, PI_INT_ADDRESS);
    wr(qts, b, XG_VECTORS, (vector << 18));
    wr(qts, b, XG_CONTROL, 0x4200 | b->widget | (b->host << 22) | (1u << 17));
    g_assert_cmphex(qtest_readq(qts, PI_PENDING) & (1u << vector), ==, 0);
    /* Arm the output pipe's slot 1 through a map RAM entry that is invalid. */
    wr(qts, b, MAP(0x1400), 0x10000000);
    wr(qts, b, GIF_RING_OUT, 0);
    wr(qts, b, GIF_START_OUT, 0x1000);
    wr(qts, b, GIF_CTL_OUT, 2 | 0xea040 | 0x10000);
    qtest_clock_step(qts, 20000000);
    g_assert_cmphex(rd(qts, b, XG_ERROR), ==, 1u << 13);
    g_assert_cmphex(qtest_readq(qts, PI_PENDING) & (1u << vector), ==,
                    1u << vector);
    qtest_quit(qts);
}

/* The IP35 driver applies no scale: a counter tick is one 80 ns host tick. */
static void test_ust_tick(const void *data)
{
    const Board *b = data;
    QTestState *qts = start_with_board(b);
    g_autofree char *path = board_path(b);

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,'property':"
        "'x-test-gif-loaded','value':true}}", path);
    wr(qts, b, GIF_UST, 0);
    qtest_clock_step(qts, 1000000);
    g_assert_cmpuint(rd(qts, b, GIF_UST), ==, 1000000 / 80);
    qtest_quit(qts);
}

/* "The PROM's widget probe": the store before the GIF load is dropped. */
static void test_prom_link_store(const void *data)
{
    const Board *b = data;
    g_autoptr(GError) error = NULL;
    g_autofree char *log_path = NULL;
    g_autofree char *device = NULL;
    g_autofree char *path = board_path(b);
    g_autofree char *log = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("sgi-dm3-log-XXXXXX", &log_path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);
    device = g_strdup_printf("-device sgi-dm3,slot=widget-%u -d unimp -D %s",
                             b->widget, log_path);
    qts = start(b, device);
    wr(qts, b, GIF_PROM_STORE, 0x0f00320d);
    wr(qts, b, GIF_PROM_STORE, 0x0f00320d);
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,'property':"
        "'x-test-gif-loaded','value':true}}", path);
    g_assert_cmphex(rd(qts, b, GIF_PROM_STORE), ==, 0);
    /* After the load the same offset is the plain register. */
    wr(qts, b, GIF_PROM_STORE, 0x00123456);
    g_assert_cmphex(rd(qts, b, GIF_PROM_STORE), ==, 0x123450);
    qtest_quit(qts);

    /* Named once as the PROM's probe, not as an unmodelled write. */
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "the PROM's widget probe stored 0xf00320d"));
    g_assert_null(strstr(strstr(log, "widget probe") + 1, "widget probe"));
    g_assert_null(strstr(log, "is not modelled"));
    unlink(log_path);
}

/* "Placement": the Tezro's board is at widget 13, beside the V12 at 12. */
static void test_with_v12(void)
{
    const uint64_t vpro_id = PIC_WIDGET(12) + XG_ID;
    QTestState *qts = start(&tezro, "-device sgi-odyssey,slot=widget-12,"
                            "product=v12 -device sgi-dm3,slot=widget-13");

    g_assert_cmphex(qtest_readl(qts, vpro_id), ==, 0xac013047);
    g_assert_cmphex((rd(qts, &tezro, XG_ID) >> 12) & 0xffff, ==, 0xc102);
    g_assert_cmphex(rd(qts, &tezro, XG_CONFIG) & 7, ==, 1);
    qtest_quit(qts);
}

/* A launch that must fail; @device is one -device argument kept whole. */
static void refused_device(const char *machine, const char *rest,
                           const char *device, const char *message)
{
    g_autofree char *line = g_strdup_printf(
        "%s -accel qtest -display none -S -qmp stdio", rest);
    g_auto(GStrv) words = g_strsplit(line, " ", -1);
    g_autoptr(GPtrArray) args = g_ptr_array_new();

    g_ptr_array_add(args, (gpointer)qtest_qemu_binary(NULL));
    g_ptr_array_add(args, (gpointer)"-M");
    g_ptr_array_add(args, (gpointer)machine);
    for (char **word = words; *word; word++) {
        if (**word) {
            g_ptr_array_add(args, *word);
        }
    }
    if (device) {
        g_ptr_array_add(args, (gpointer)"-device");
        g_ptr_array_add(args, (gpointer)device);
    }
    g_ptr_array_add(args, NULL);
    assert_launch_rejected((const char *const *)args->pdata, message);
}

static void refused(const char *machine, const char *rest,
                    const char *message)
{
    refused_device(machine, rest, NULL, message);
}

/* The IP53 launch's arguments: processors, the IO9's storage and the PROM. */
static char *ip53_args(const char *cpu, const char *more)
{
    g_autofree char *drives = storage();

    return g_strdup_printf("%s %s -bios %s %s", cpu, drives, prom_path, more);
}

/*
 * The qtest accelerator skips the machine's list of -device types, so start
 * the board the way a user does, on the default accelerator.
 */
static void cli_accepts_dm3(const Board *b)
{
    g_autofree char *more = g_strdup_printf(
        "-display none -S -qmp stdio -device sgi-dm3,slot=widget-%u",
        b->widget);
    g_autofree char *line = ip53_args(b->cpu, more);
    const char commands[] = "{\"execute\":\"qmp_capabilities\"}\n"
                            "{\"execute\":\"quit\"}\n";
    g_auto(GStrv) words = g_strsplit(line, " ", -1);
    g_autoptr(GPtrArray) args = g_ptr_array_new();
    g_autofree char *error_output = NULL;
    GPid pid;
    int input_fd, error_fd, status;
    GIOChannel *channel;

    g_ptr_array_add(args, (gpointer)qtest_qemu_binary(NULL));
    g_ptr_array_add(args, (gpointer)"-M");
    g_ptr_array_add(args, (gpointer)b->machine);
    for (char **word = words; *word; word++) {
        if (**word) {
            g_ptr_array_add(args, *word);
        }
    }
    g_ptr_array_add(args, NULL);
    g_assert_true(g_spawn_async_with_pipes(NULL, (char **)args->pdata, NULL,
                    G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL,
                    SGI_NO_CORE, NULL, &pid, &input_fd, NULL, &error_fd,
                    NULL));
    g_assert_cmpint(qemu_write_full(input_fd, commands, sizeof(commands) - 1),
                    ==, sizeof(commands) - 1);
    close(input_fd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    channel = g_io_channel_unix_new(error_fd);
    g_io_channel_read_to_end(channel, &error_output, NULL, NULL);
    g_io_channel_unref(channel);
    close(error_fd);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, 0);
    g_assert_null(strstr(error_output, "dynamic sysbus"));
}

static void test_cli_accepts_dm3(const void *data)
{
    cli_accepts_dm3(data);
}

/* Placements no source gives are refused, not guessed. */
static void test_refusals(void)
{
    static const char *const io9 =
        ",nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9";
    static const char *const one_cpu =
        "-cpu R16000,reset-mode=0x009bad85 -smp 1 -m 4G";
    g_autofree char *one = g_strdup_printf(
        "tezro,topology=tezro-one-processor%s", io9);
    g_autofree char *rack = g_strdup_printf(
        "tezro,topology=tezro-rack-ip53%s", io9);
    g_autofree char *args = NULL;

    /* Each machine's board has its own widget. */
    args = ip53_args(tezro.cpu, "-device sgi-dm3,slot=widget-12");
    refused(tezro.machine, args, "the DM3 of topology 'tezro-ip53' is at "
            "widget-13, not widget-12");
    g_clear_pointer(&args, g_free);
    args = ip53_args(onyx350.cpu, "-device sgi-dm3,slot=widget-13");
    refused(onyx350.machine, args, "the DM3 of topology 'onyx350-ip53' is at "
            "widget-12, not widget-13");
    g_clear_pointer(&args, g_free);
    /* The guide lists the board for 2 and 4 processors only. */
    args = ip53_args(one_cpu, "-device sgi-dm3,slot=widget-13");
    refused(one, args,
            "no source places the DM3 on topology 'tezro-one-processor'");
    g_clear_pointer(&args, g_free);
    /* The rack's slot and widget are unknown. */
    args = ip53_args(tezro.cpu, "-device sgi-dm3,slot=widget-13");
    refused(rack, args,
            "no source places the DM3 on topology 'tezro-rack-ip53'");
    g_clear_pointer(&args, g_free);
    /* A V12 and the board are exclusive on the Onyx 350. */
    args = ip53_args(onyx350.cpu,
                     "-device sgi-odyssey,slot=widget-12,product=v12 "
                     "-device sgi-dm3,slot=widget-12");
    refused(onyx350.machine, args, "slot widget-12 already holds a pipe");
    g_clear_pointer(&args, g_free);
    args = ip53_args(onyx350.cpu,
                     "-device sgi-dm3,slot=widget-12 "
                     "-device sgi-odyssey,slot=widget-12,product=v12");
    refused(onyx350.machine, args,
            "graphics slot widget-12 already holds the DM3");
    g_clear_pointer(&args, g_free);
    /* The Tezro's widget 13 is the board's, not a pipe's. */
    args = ip53_args(tezro.cpu,
                     "-device sgi-dm3,slot=widget-13 "
                     "-device sgi-odyssey,slot=widget-13,product=v12");
    refused(tezro.machine, args, "topology 'tezro-ip53' has no "
            "graphics slot widget-13");
    g_clear_pointer(&args, g_free);
    /* One board per machine. */
    args = ip53_args(tezro.cpu, "-device sgi-dm3,slot=widget-13 "
                     "-device sgi-dm3,slot=widget-13");
    refused(tezro.machine, args, "slot widget-13 already holds a DM3");
    g_clear_pointer(&args, g_free);
}

/* Machines that do not place the board refuse it, however they place others. */
static void test_other_machines(void)
{
    g_autofree char *octane = g_strdup_printf(
        "-m 256M -cpu R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654,"
        "reset-mode=0x1aa683 -bios %s -device sgi-dm3,slot=widget-10",
        flash_path);
    g_autofree char *octane_claimed = g_strdup_printf(
        "-m 256M -cpu R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654,"
        "reset-mode=0x1aa683 -bios %s -device sgi-dm3,slot=widget-10,"
        "claimed=on,board-part=030-1927-003", flash_path);
    g_autofree char *o300 = ip53_args("-cpu R14000 -smp 2",
                                      "-device sgi-dm3,slot=io2");
    g_autofree char *ixbrick = ip53_args("-cpu R12000 -smp 8 -m 8192",
                                         "-device sgi-dm3,slot=io2");
    g_autofree char *o3k = ip53_args("-cpu R12000 -smp 4",
                                     "-device sgi-dm3,slot=io2");

    refused("octane2", octane, "fits only the widget");
    refused("onyx2,topology=onyx2-deskside",
            "-smp 2 -m 128M -device sgi-dm3,slot=io2",
            "fits only the widget");
    /* Claiming the board is the machine's act, not a property. */
    refused("octane2", octane_claimed, "claimed");
    refused("onyx2,topology=onyx2-deskside",
            "-smp 2 -m 128M -device sgi-dm3,slot=io2,claimed=on", "claimed");
    refused("origin300", o300, "has no XIO slots");
    refused("origin3000,topology=origin3200", o3k, "has no XIO slots");
    /* An I-brick's bridges are no X-brick's slots. */
    refused("origin3000,topology=origin3200-with-ixbrick", ixbrick,
            "has no XIO slots");
}

/* The Origin 3000's X-brick: a node reads its XBridge's ports at widget w. */
#define XBRICK_WIDGET(w) (SPACE_IO + (uint64_t)(w) * 0x1000000)
#define XBRICK_ARGS "-M origin3000,topology=origin3200-xbrick -cpu R12000 " \
    "-smp 8 -m 8192 -nodefaults -display none -S -bios "

/*
 * A read through the second C-brick, whose cable reaches the X-brick: false
 * when nothing answers at the widget.
 */
static bool xbrick_try_read(QTestState *qts, unsigned widget, uint32_t off,
                            uint32_t *value)
{
    g_autofree char *command = g_strdup_printf("xp/1wx 0x%" PRIx64,
                                               XBRICK_WIDGET(widget) + off);
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute':'human-monitor-command','arguments':"
        "{'command-line':%s,'cpu-index':4}}", command);
    const char *text = qdict_get_str(reply, "return");
    const char *colon = strchr(text, ':');
    unsigned int parsed = 0;

    if (strstr(text, "Cannot access memory") || !colon ||
        sscanf(colon + 1, "%x", &parsed) != 1) {
        return false;
    }
    *value = parsed;
    return true;
}

static uint32_t xbrick_read(QTestState *qts, unsigned widget, uint32_t off)
{
    uint32_t value = 0;

    g_assert_true(xbrick_try_read(qts, widget, off, &value));
    return value;
}

/* "Placement": any of the X-brick's four widgets, as a software expectation. */
static void test_xbrick_recognition(void)
{
    static const unsigned widgets[] = { 8, 9, 12, 13 };

    for (unsigned i = 0; i < G_N_ELEMENTS(widgets); i++) {
        g_autofree char *path = g_strdup_printf("/machine/module3/widget-%u",
                                                widgets[i]);
        QTestState *qts = qtest_initf(XBRICK_ARGS "%s "
                                      "-device sgi-dm3,slot=widget-%u",
                                      prom_path, widgets[i]);
        g_autofree char *type = qom_str(qts, path, "type");
        g_autofree char *part = qom_str(qts, path, "board-part");
        uint32_t id = xbrick_read(qts, widgets[i], XG_ID);
        uint32_t word = 0;

        g_assert_cmpstr(type, ==, "sgi-dm3");
        /* No source gives an Origin 3000 assembly: the Tezro's stands in. */
        g_assert_cmpstr(part, ==, "030-1927-003");
        g_assert_cmphex((id >> 12) & 0xffff, ==, 0xc102);
        g_assert_cmpuint((id >> 1) & 0x7ff, ==, 682);
        g_assert_cmpuint(xbrick_read(qts, widgets[i], XG_CONFIG) & 7, ==, 1);
        /* The three other slots stay empty, as without a board. */
        for (unsigned other = 0; other < G_N_ELEMENTS(widgets); other++) {
            g_autofree char *empty = g_strdup_printf(
                "/machine/module3/widget-%u", widgets[other]);
            g_autofree char *kind = qom_str(qts, empty, "type");

            g_assert_true(other == i ? kind != NULL : kind == NULL);
            /* Only the board's own widget is decoded. */
            g_assert_true(other == i ||
                          !xbrick_try_read(qts, widgets[other], XG_ID, &word));
        }
        qtest_quit(qts);
    }
}

/* With no board, nothing answers at the X-brick's slot widgets. */
static void test_xbrick_empty(void)
{
    static const unsigned slots[] = { 8, 9, 12, 13 };
    QTestState *qts = qtest_initf(XBRICK_ARGS "%s", prom_path);

    for (unsigned i = 0; i < G_N_ELEMENTS(slots); i++) {
        uint32_t word = 0;

        g_assert_false(xbrick_try_read(qts, slots[i], XG_ID, &word));
    }
    qtest_quit(qts);
}

static void xbrick_refused(const char *devices, const char *message)
{
    g_autofree char *args = g_strdup_printf(
        "-cpu R12000 -smp 8 -m 8192 -bios %s %s", prom_path, devices);

    refused("origin3000,topology=origin3200-xbrick", args, message);
}

/* Only the X-brick's four widgets take the board, and only one board. */
static void test_xbrick_refusals(void)
{
    /* The cable's port and the chip's other Crosstown2 port are no slot. */
    xbrick_refused("-device sgi-dm3,slot=widget-10",
                   "takes the DM3 at widget-8, -9, -12 or -13");
    xbrick_refused("-device sgi-dm3,slot=widget-11",
                   "takes the DM3 at widget-8, -9, -12 or -13");
    xbrick_refused("-device sgi-dm3,slot=io2", "goes in an X-brick widget");
    /* Only the canonical spelling of a widget names a slot. */
    xbrick_refused("-device sgi-dm3,slot=widget-08",
                   "takes the DM3 at widget-8, -9, -12 or -13, not widget-08");
    xbrick_refused("-device sgi-dm3,slot=widget-+8",
                   "takes the DM3 at widget-8, -9, -12 or -13, not widget-+8");
    {
        g_autofree char *args = g_strdup_printf(
            "-cpu R12000 -smp 8 -m 8192 -bios %s", prom_path);

        refused_device("origin3000,topology=origin3200-xbrick", args,
                       "sgi-dm3,slot=widget- 8",
                       "takes the DM3 at widget-8, -9, -12 or -13, "
                       "not widget- 8");
    }
    xbrick_refused("-device sgi-dm3,slot=widget-8 "
                   "-device sgi-dm3,slot=widget-9",
                   "slot widget-9 already holds a DM3");
}

int main(int argc, char **argv)
{
    int result;

    g_test_init(&argc, &argv, NULL);
    prom_path = temporary("sgi-dm3-prom-XXXXXX.bin", PROM_SIZE, 0);
    flash_path = temporary("sgi-dm3-flash-XXXXXX", 4, 0xff);
    data_path = temporary("sgi-dm3-data-XXXXXX", 0x8000, 0);
    clock_path = temporary("sgi-dm3-clock-XXXXXX", 16, 0);

    qtest_add_data_func("/sgi-dm3/tezro/recognition", &tezro,
                        test_recognition);
    qtest_add_data_func("/sgi-dm3/onyx350/recognition", &onyx350,
                        test_recognition);
    qtest_add_data_func("/sgi-dm3/tezro/link", &tezro, test_link);
    qtest_add_data_func("/sgi-dm3/onyx350/link", &onyx350, test_link);
    qtest_add_data_func("/sgi-dm3/tezro/identity", &tezro, test_identity);
    qtest_add_data_func("/sgi-dm3/onyx350/identity", &onyx350, test_identity);
    qtest_add_data_func("/sgi-dm3/tezro/prom-onewire", &tezro,
                        test_prom_onewire);
    qtest_add_data_func("/sgi-dm3/onyx350/prom-onewire", &onyx350,
                        test_prom_onewire);
    qtest_add_data_func("/sgi-dm3/tezro/error-interrupt", &tezro,
                        test_error_interrupt);
    qtest_add_data_func("/sgi-dm3/onyx350/error-interrupt", &onyx350,
                        test_error_interrupt);
    qtest_add_data_func("/sgi-dm3/tezro/prom-link-store", &tezro,
                        test_prom_link_store);
    qtest_add_data_func("/sgi-dm3/onyx350/prom-link-store", &onyx350,
                        test_prom_link_store);
    qtest_add_data_func("/sgi-dm3/tezro/ust-tick", &tezro, test_ust_tick);
    qtest_add_data_func("/sgi-dm3/onyx350/ust-tick", &onyx350, test_ust_tick);
    qtest_add_data_func("/sgi-dm3/tezro/cli", &tezro, test_cli_accepts_dm3);
    qtest_add_data_func("/sgi-dm3/onyx350/cli", &onyx350,
                        test_cli_accepts_dm3);
    qtest_add_func("/sgi-dm3/tezro/with-v12", test_with_v12);
    qtest_add_func("/sgi-dm3/refusals", test_refusals);
    qtest_add_func("/sgi-dm3/other-machines", test_other_machines);
    qtest_add_func("/sgi-dm3/xbrick/recognition", test_xbrick_recognition);
    qtest_add_func("/sgi-dm3/xbrick/empty", test_xbrick_empty);
    qtest_add_func("/sgi-dm3/xbrick/refusals", test_xbrick_refusals);
    result = g_test_run();
    unlink(prom_path);
    unlink(flash_path);
    unlink(data_path);
    unlink(clock_path);
    g_free(prom_path);
    g_free(flash_path);
    g_free(data_path);
    g_free(clock_path);
    return result;
}
