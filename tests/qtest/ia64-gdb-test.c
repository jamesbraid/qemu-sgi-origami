/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * IA-64 gdbstub: the raw register layout and instruction breakpoints.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#include <sys/socket.h>
#include <sys/un.h>

#define CODE_BASE       0x2000
#define REPLY_SIZE      (16 * 1024)
#define G_PACKET_BYTES  4720

/*
 * Register numbers and byte offsets as GDB's raw ia64 layout fixes them,
 * written out here rather than derived from the stub's own constants.
 */
enum {
    REG_FR0 = 128,
    REG_PR0 = 256,
    REG_BR0 = 320,
    REG_VFP = 328,
    REG_VRAP = 329,
    REG_PR = 330,
    REG_IP = 331,
    REG_PSR = 332,
    REG_CFM = 333,
    REG_AR0 = 334,
    REG_COUNT = 462,
};

static const struct {
    const char *name;
    unsigned first;
    unsigned count;
    unsigned size;
    unsigned offset;
} groups[] = {
    { "GR", 0, 128, 8, 0 },
    { "FR", REG_FR0, 128, 16, 1024 },
    { "PR bits", REG_PR0, 64, 8, 3072 },
    { "BR", REG_BR0, 8, 8, 3584 },
    { "VFP", REG_VFP, 1, 8, 3648 },
    { "VRAP", REG_VRAP, 1, 8, 3656 },
    { "PR word", REG_PR, 1, 8, 3664 },
    { "IP", REG_IP, 1, 8, 3672 },
    { "PSR", REG_PSR, 1, 8, 3680 },
    { "CFM", REG_CFM, 1, 8, 3688 },
    { "AR", REG_AR0, 128, 8, 3696 },
};

typedef struct {
    QTestState *qts;
    int gdb;
    char *dir;
    char *socket_path;
} Stub;

static int gdb_connect(const char *path)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    struct timeval timeout = { .tv_sec = 20 };
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpuint(strlen(path), <, sizeof(addr.sun_path));
    g_strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
    g_assert_cmpint(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                               sizeof(timeout)), ==, 0);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&addr, sizeof(addr)), ==, 0);
    return fd;
}

static char gdb_byte(int fd)
{
    char c;

    g_assert_cmpint(read(fd, &c, 1), ==, 1);
    return c;
}

/* Read one packet, check its checksum and acknowledge it. */
static void gdb_reply(int fd, char *reply, size_t size)
{
    unsigned int sum = 0, expected;
    size_t n = 0;
    char c;

    do {
        c = gdb_byte(fd);
    } while (c != '$');
    while ((c = gdb_byte(fd)) != '#') {
        g_assert_cmpuint(n + 1, <, size);
        reply[n++] = c;
        sum += (unsigned char)c;
    }
    expected = g_ascii_xdigit_value(gdb_byte(fd)) << 4;
    expected |= g_ascii_xdigit_value(gdb_byte(fd));
    g_assert_cmpuint(sum & 0xff, ==, expected);
    reply[n] = 0;
    g_assert_cmpint(write(fd, "+", 1), ==, 1);
}

static void gdb_send(int fd, const char *command)
{
    g_autofree char *packet = NULL;
    unsigned int sum = 0;

    for (const char *p = command; *p; p++) {
        sum += (unsigned char)*p;
    }
    packet = g_strdup_printf("$%s#%02x", command, sum & 0xff);
    g_assert_cmpint(write(fd, packet, strlen(packet)), ==, strlen(packet));
    g_assert_cmpint(gdb_byte(fd), ==, '+');
}

static void gdb_cmd(int fd, const char *command, char *reply, size_t size)
{
    gdb_send(fd, command);
    gdb_reply(fd, reply, size);
}

static void gdb_expect(int fd, const char *command, const char *expected)
{
    char reply[64];

    gdb_cmd(fd, command, reply, sizeof(reply));
    g_assert_cmpstr(reply, ==, expected);
}

static void stub_start(Stub *s)
{
    s->dir = g_dir_make_tmp("ia64-gdb-XXXXXX", NULL);
    g_assert_nonnull(s->dir);
    s->socket_path = g_build_filename(s->dir, "gdb.sock", NULL);
    s->qts = qtest_initf("-machine none -cpu madison-1600-3m -m 16M "
                         "-accel tcg -S -device loader,addr=0x%x,cpu-num=0 "
                         "-chardev socket,path=%s,server=on,wait=off,id=gdb0 "
                         "-gdb chardev:gdb0", CODE_BASE, s->socket_path);
    s->gdb = gdb_connect(s->socket_path);
}

static void stub_stop(Stub *s)
{
    close(s->gdb);
    qtest_quit(s->qts);
    unlink(s->socket_path);
    rmdir(s->dir);
    g_free(s->socket_path);
    g_free(s->dir);
}

/* A register value as the stub sends it: little-endian bytes in hex. */
static void put_le64(char *out, uint64_t value)
{
    for (int i = 0; i < 8; i++) {
        sprintf(out + 2 * i, "%02x", (unsigned)((value >> (8 * i)) & 0xff));
    }
}

static uint64_t get_le64(const char *hex)
{
    uint64_t value = 0;

    for (int i = 7; i >= 0; i--) {
        value = (value << 8) |
                (g_ascii_xdigit_value(hex[2 * i]) << 4) |
                g_ascii_xdigit_value(hex[2 * i + 1]);
    }
    return value;
}

static void write_reg64(Stub *s, unsigned reg, uint64_t value)
{
    char command[64];

    snprintf(command, sizeof(command), "P%x=", reg);
    put_le64(command + strlen(command), value);
    gdb_expect(s->gdb, command, "OK");
}

static void write_reg128(Stub *s, unsigned reg, uint64_t low, uint64_t high)
{
    char command[64];

    snprintf(command, sizeof(command), "P%x=", reg);
    put_le64(command + strlen(command), low);
    put_le64(command + strlen(command), high);
    gdb_expect(s->gdb, command, "OK");
}

/* The 16 or 8 hex-byte slice of the g packet that holds one register. */
static const char *packet_slot(const char *packet, unsigned reg)
{
    for (unsigned i = 0; i < G_N_ELEMENTS(groups); i++) {
        if (reg >= groups[i].first &&
            reg < groups[i].first + groups[i].count) {
            return packet + 2 * (groups[i].offset +
                                 (reg - groups[i].first) * groups[i].size);
        }
    }
    g_assert_not_reached();
}

static unsigned reg_size(unsigned reg)
{
    for (unsigned i = 0; i < G_N_ELEMENTS(groups); i++) {
        if (reg >= groups[i].first &&
            reg < groups[i].first + groups[i].count) {
            return groups[i].size;
        }
    }
    g_assert_not_reached();
}

static char *read_g(Stub *s)
{
    char *packet = g_malloc(REPLY_SIZE);

    gdb_cmd(s->gdb, "g", packet, REPLY_SIZE);
    return packet;
}

static void assert_slot(const char *packet, unsigned reg, uint64_t expected)
{
    g_assert_cmphex(get_le64(packet_slot(packet, reg)), ==, expected);
}

static void test_g_packet_size(void)
{
    Stub s;
    uint64_t total = 0;
    unsigned regs = 0;
    g_autofree char *packet = NULL;
    char reply[64];

    /* The table itself must describe 462 registers in 4720 bytes. */
    for (unsigned i = 0; i < G_N_ELEMENTS(groups); i++) {
        g_assert_cmpuint(groups[i].offset, ==, total);
        total += (uint64_t)groups[i].count * groups[i].size;
        regs += groups[i].count;
    }
    g_assert_cmpuint(total, ==, G_PACKET_BYTES);
    g_assert_cmpuint(regs, ==, REG_COUNT);

    stub_start(&s);
    packet = read_g(&s);
    g_assert_cmpuint(strlen(packet), ==, 2 * G_PACKET_BYTES);

    /* The last register exists and the next one does not. */
    gdb_cmd(s.gdb, "p1cd", reply, sizeof(reply));
    g_assert_cmpuint(strlen(reply), ==, 16);
    gdb_expect(s.gdb, "p1ce", "E14");
    stub_stop(&s);
}

/* Every register read singly equals its slice of the g packet. */
static void test_p_agrees_with_g(void)
{
    Stub s;
    g_autofree char *packet = NULL;
    char command[16], reply[64];

    stub_start(&s);
    packet = read_g(&s);
    for (unsigned reg = 0; reg < REG_COUNT; reg++) {
        snprintf(command, sizeof(command), "p%x", reg);
        gdb_cmd(s.gdb, command, reply, sizeof(reply));
        g_assert_cmpuint(strlen(reply), ==, 2 * reg_size(reg));
        g_assert_cmpint(strncmp(reply, packet_slot(packet, reg),
                                strlen(reply)), ==, 0);
    }
    stub_stop(&s);
}

static void test_general_registers(void)
{
    Stub s;
    g_autofree char *packet = NULL;
    g_autofree char *registers = NULL;

    stub_start(&s);
    write_reg64(&s, 0, 0x1111);
    write_reg64(&s, 1, 0x0102030405060708ULL);
    write_reg64(&s, 127, 0x1122334455667788ULL);
    packet = read_g(&s);
    /* r0 is hard-wired to zero. */
    assert_slot(packet, 0, 0);
    assert_slot(packet, 1, 0x0102030405060708ULL);
    assert_slot(packet, 127, 0x1122334455667788ULL);
    registers = qtest_hmp(s.qts, "info registers");
    g_assert_nonnull(strstr(registers, "r1   0x0102030405060708"));
    g_assert_nonnull(strstr(registers, "r127 0x1122334455667788"));
    stub_stop(&s);
}

static void test_floating_point_registers(void)
{
    Stub s;
    g_autofree char *packet = NULL;
    const char *slot;

    stub_start(&s);
    write_reg128(&s, REG_FR0 + 2, 0x8000000000000000ULL, 0x1003e);
    write_reg128(&s, REG_FR0 + 127, 0xc000000000000000ULL, 0x1ffff);
    packet = read_g(&s);
    /* f0 is +0.0 and f1 is +1.0, each 16 bytes on the wire. */
    assert_slot(packet, REG_FR0, 0);
    g_assert_cmphex(get_le64(packet_slot(packet, REG_FR0) + 16), ==, 0);
    slot = packet_slot(packet, REG_FR0 + 1);
    g_assert_cmphex(get_le64(slot), ==, 0x8000000000000000ULL);
    g_assert_cmphex(get_le64(slot + 16), ==, 0xffff);
    slot = packet_slot(packet, REG_FR0 + 2);
    g_assert_cmphex(get_le64(slot), ==, 0x8000000000000000ULL);
    g_assert_cmphex(get_le64(slot + 16), ==, 0x1003e);
    slot = packet_slot(packet, REG_FR0 + 127);
    g_assert_cmphex(get_le64(slot), ==, 0xc000000000000000ULL);
    g_assert_cmphex(get_le64(slot + 16), ==, 0x1ffff);
    stub_stop(&s);
}

static void test_predicate_and_branch_registers(void)
{
    Stub s;
    g_autofree char *packet = NULL;
    g_autofree char *registers = NULL;

    stub_start(&s);
    write_reg64(&s, REG_PR0 + 5, 1);
    write_reg64(&s, REG_PR0 + 63, 1);
    write_reg64(&s, REG_BR0, 0xb0b0b0b0b0b0b0b0ULL);
    write_reg64(&s, REG_BR0 + 7, 0x0707070707070707ULL);
    packet = read_g(&s);
    assert_slot(packet, REG_PR0, 1);
    assert_slot(packet, REG_PR0 + 5, 1);
    assert_slot(packet, REG_PR0 + 6, 0);
    assert_slot(packet, REG_PR0 + 63, 1);
    assert_slot(packet, REG_BR0, 0xb0b0b0b0b0b0b0b0ULL);
    assert_slot(packet, REG_BR0 + 7, 0x0707070707070707ULL);
    /* The predicate word packs the same bits, p0 included. */
    assert_slot(packet, REG_PR, 1 | (1 << 5) | (1ULL << 63));
    registers = qtest_hmp(s.qts, "info registers");
    g_assert_nonnull(strstr(registers, "p4: 0 p5: 1 p6: 0"));
    g_assert_nonnull(strstr(registers, "b0: 0xb0b0b0b0b0b0b0b0"));
    g_assert_nonnull(strstr(registers, "b4: 0x0000000000000000 b5: "
                                       "0x0000000000000000 b6: "
                                       "0x0000000000000000 b7: "
                                       "0x0707070707070707"));
    stub_stop(&s);
}

static void test_virtual_registers_are_zero(void)
{
    Stub s;
    g_autofree char *packet = NULL;

    stub_start(&s);
    packet = read_g(&s);
    assert_slot(packet, REG_VFP, 0);
    assert_slot(packet, REG_VRAP, 0);
    stub_stop(&s);
}

static void test_ip_psr_cfm_and_application_registers(void)
{
    Stub s;
    g_autofree char *packet = NULL;
    g_autofree char *registers = NULL;
    g_autofree char *psr = NULL;

    stub_start(&s);
    write_reg64(&s, REG_AR0 + 65, 0xa5a5a5a5a5a5a5a5ULL);
    write_reg64(&s, REG_AR0 + 66, 0x15);
    packet = read_g(&s);
    assert_slot(packet, REG_IP, CODE_BASE);
    /* Reset leaves sof at 96 and every other CFM field zero. */
    assert_slot(packet, REG_CFM, 96);
    assert_slot(packet, REG_AR0 + 65, 0xa5a5a5a5a5a5a5a5ULL);
    assert_slot(packet, REG_AR0 + 66, 0x15);
    registers = qtest_hmp(s.qts, "info registers");
    g_assert_nonnull(strstr(registers, "IP: 0x0000000000002000"));
    g_assert_nonnull(strstr(registers, "CFM: sof=96 sol=0 "));
    psr = g_strdup_printf("PSR: 0x%016" PRIx64,
                          get_le64(packet_slot(packet, REG_PSR)));
    g_assert_nonnull(strstr(registers, psr));
    g_assert_nonnull(strstr(registers, "AR.LC: 0xa5a5a5a5a5a5a5a5 "
                                       "AR.EC: 0x0000000000000015"));

    /* A new IP shows in the monitor as well. */
    write_reg64(&s, REG_IP, CODE_BASE + 0x10);
    g_free(registers);
    registers = qtest_hmp(s.qts, "info registers");
    g_assert_nonnull(strstr(registers, "IP: 0x0000000000002010"));
    stub_stop(&s);
}

/* Writing the whole g packet back changes nothing and fails nowhere. */
static void test_g_echo_is_stable(void)
{
    Stub s;
    g_autofree char *before = NULL;
    g_autofree char *after = NULL;
    g_autofree char *command = NULL;

    stub_start(&s);
    write_reg64(&s, 5, 0x55);
    write_reg128(&s, REG_FR0 + 9, 0x8000000000000000ULL, 0x1003e);
    before = read_g(&s);
    command = g_strdup_printf("G%s", before);
    gdb_expect(s.gdb, command, "OK");
    after = read_g(&s);
    g_assert_cmpstr(before, ==, after);
    stub_stop(&s);
}

#define NOP (UINT64_C(1) << 27)
#define BP_STORE_ADDR   0x1000
#define BP_STORE_VALUE  0x42

static void bundle(QTestState *s, uint64_t addr, unsigned template,
                   uint64_t a, uint64_t b, uint64_t c)
{
    uint8_t bytes[16];

    stq_le_p(bytes, template | (a << 5) | (b << 46));
    stq_le_p(bytes + 8, (b >> 18) | (c << 23));
    qtest_memwrite(s, addr, bytes, sizeof(bytes));
}

static uint64_t adds(unsigned dest, int imm, unsigned source)
{
    unsigned v = (unsigned)imm & 0x3fff;

    return (UINT64_C(8) << 37) | (UINT64_C(2) << 34) |
           ((uint64_t)(v >> 13) << 36) |
           ((uint64_t)((v >> 7) & 0x3f) << 27) |
           ((uint64_t)source << 20) | ((uint64_t)(v & 0x7f) << 13) |
           (dest << 6);
}

static uint64_t st8(unsigned base, unsigned source)
{
    return (UINT64_C(4) << 37) | (UINT64_C(0x33) << 30) |
           ((uint64_t)base << 20) | (source << 13);
}

static uint64_t branch_to_self(void)
{
    return UINT64_C(4) << 37;
}

/* Set r10 and r13, idle, store r13 at [r10], then spin on a branch. */
static void breakpoint_program(QTestState *s)
{
    bundle(s, CODE_BASE, 1, adds(10, BP_STORE_ADDR, 0),
           adds(13, BP_STORE_VALUE, 0), NOP);
    bundle(s, CODE_BASE + 0x10, 1, NOP, NOP, NOP);
    bundle(s, CODE_BASE + 0x20, 8, NOP, st8(10, 13), NOP);
    bundle(s, CODE_BASE + 0x30, 0x11, NOP, NOP, branch_to_self());
}

static uint64_t read_ip(Stub *s)
{
    char reply[64];

    gdb_cmd(s->gdb, "p14b", reply, sizeof(reply));
    return get_le64(reply);
}

static void wait_for_store(Stub *s)
{
    gint64 deadline = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;

    while (qtest_readq(s->qts, BP_STORE_ADDR) != BP_STORE_VALUE) {
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        g_usleep(10000);
    }
}

/* Interrupt the running guest the way gdb's ^C does. */
static void interrupt(Stub *s, const char *expected)
{
    char reply[64];

    g_assert_cmpint(write(s->gdb, "\003", 1), ==, 1);
    gdb_reply(s->gdb, reply, sizeof(reply));
    g_assert_cmpstr(reply, ==, expected);
}

static void test_no_breakpoint_runs_on(void)
{
    Stub s;

    stub_start(&s);
    breakpoint_program(s.qts);
    gdb_send(s.gdb, "vCont;c");
    wait_for_store(&s);
    interrupt(&s, "T02thread:01;");
    g_assert_cmphex(read_ip(&s), ==, CODE_BASE + 0x30);
    stub_stop(&s);
}

/* Z0 at an address the guest reaches stops it there, before the bundle runs. */
static void test_z0_stops_before_the_bundle(void)
{
    Stub s;
    char reply[64];

    stub_start(&s);
    breakpoint_program(s.qts);
    gdb_expect(s.gdb, "Z0,2020,1", "OK");
    gdb_send(s.gdb, "vCont;c");
    gdb_reply(s.gdb, reply, sizeof(reply));
    g_assert_cmpstr(reply, ==, "T05thread:01;");
    g_assert_cmphex(read_ip(&s), ==, CODE_BASE + 0x20);
    g_assert_cmphex(qtest_readq(s.qts, BP_STORE_ADDR), ==, 0);

    /* Removed, the same run reaches the store. */
    gdb_expect(s.gdb, "z0,2020,1", "OK");
    gdb_send(s.gdb, "vCont;c");
    wait_for_store(&s);
    interrupt(&s, "T02thread:01;");
    stub_stop(&s);
}

#define SLOT_BUNDLE CODE_BASE

/* A bundle that counts in r10, r11 and r12, then a spin loop or a loop back. */
static void slot_program(QTestState *s, bool loop)
{
    uint64_t back = (UINT64_C(4) << 37) | (UINT64_C(1) << 36) |
                    (UINT64_C(0xfffff) << 13);

    bundle(s, SLOT_BUNDLE, 0, adds(10, 1, 10), adds(11, 1, 11),
           adds(12, 1, 12));
    bundle(s, SLOT_BUNDLE + 0x10, 0x11, NOP, NOP,
           loop ? back : branch_to_self());
}

static void slot_z0(Stub *s, unsigned slot, bool insert)
{
    char command[32];

    snprintf(command, sizeof(command), "%c0,%x,0", insert ? 'Z' : 'z',
             SLOT_BUNDLE | slot);
    gdb_expect(s->gdb, command, "OK");
}

static uint64_t read_reg(Stub *s, unsigned reg)
{
    char command[16], reply[64];

    snprintf(command, sizeof(command), "p%x", reg);
    gdb_cmd(s->gdb, command, reply, sizeof(reply));
    return get_le64(reply);
}

/* The stop is in the bundle at this slot, and only the slots below it ran. */
static void expect_slot_stop(Stub *s, unsigned slot)
{
    char reply[64];
    uint64_t passes;

    gdb_reply(s->gdb, reply, sizeof(reply));
    g_assert_cmpstr(reply, ==, "T05thread:01;");
    g_assert_cmphex(read_ip(s), ==, SLOT_BUNDLE);
    g_assert_cmpuint((read_reg(s, REG_PSR) >> 41) & 3, ==, slot);
    passes = read_reg(s, 12);
    for (unsigned i = 0; i < 2; i++) {
        g_assert_cmphex(read_reg(s, 10 + i), ==, passes + (i < slot));
    }
}

static void test_z0_slot_stops(const void *data)
{
    unsigned slot = GPOINTER_TO_UINT(data);
    Stub s;

    stub_start(&s);
    slot_program(s.qts, false);
    slot_z0(&s, slot, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, slot);
    stub_stop(&s);
}

/* A step from the stop runs the slot and does not hit the breakpoint again. */
static void test_z0_slot_step_over(void)
{
    Stub s;
    char reply[64];

    stub_start(&s);
    slot_program(s.qts, false);
    slot_z0(&s, 2, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 2);
    gdb_send(s.gdb, "vCont;s");
    gdb_reply(s.gdb, reply, sizeof(reply));
    g_assert_cmpstr(reply, ==, "T05thread:01;");
    g_assert_cmphex(read_ip(&s), ==, SLOT_BUNDLE + 0x10);
    g_assert_cmphex(read_reg(&s, 12), ==, 1);
    stub_stop(&s);
}

/* A block that starts mid-bundle checks its own slot, so a resume re-hits. */
static void test_z0_slot_resume_rehits(void)
{
    Stub s;

    stub_start(&s);
    slot_program(s.qts, false);
    slot_z0(&s, 1, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    stub_stop(&s);
}

/* Let the guest run, then stop it the way gdb's ^C does. */
static void run_then_interrupt(Stub *s)
{
    gdb_send(s->gdb, "vCont;c");
    g_usleep(300000);
    interrupt(s, "T02thread:01;");
}

/* Another breakpoint on the page keeps its blocks one bundle long. */
static void stub_loop(Stub *s)
{
    stub_start(s);
    slot_program(s->qts, true);
    gdb_expect(s->gdb, "Z0,2ff0,0", "OK");
}

/* A breakpoint inserted after the bundle ran must stop it. */
static void test_z0_slot_inserted_while_running(void)
{
    Stub s;

    stub_loop(&s);
    run_then_interrupt(&s);
    g_assert_cmphex(read_reg(&s, 12), !=, 0);
    slot_z0(&s, 1, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    stub_stop(&s);
}

/*
 * A removed breakpoint must not stop again, an inserted one must. A slot 0
 * breakpoint fires on a resume at slot 1: the lookup sees only the bundle.
 */
static void test_z0_slot_removed_after_stop(void)
{
    Stub s;

    stub_loop(&s);
    slot_z0(&s, 1, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    slot_z0(&s, 1, false);
    run_then_interrupt(&s);
    slot_z0(&s, 1, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    slot_z0(&s, 1, false);
    slot_z0(&s, 0, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    stub_stop(&s);
}

/* Slot 1 must start an instruction group but follows slot 0 in one. */
static void test_z0_slot_stop_keeps_group_state(void)
{
    Stub s;

    stub_start(&s);
    bundle(s.qts, SLOT_BUNDLE, 8, adds(10, 1, 10), UINT64_C(0xc) << 27, NOP);
    bundle(s.qts, 0x5400, 0x11, NOP, NOP, branch_to_self());
    slot_z0(&s, 1, true);
    gdb_send(s.gdb, "vCont;c");
    expect_slot_stop(&s, 1);
    slot_z0(&s, 1, false);
    run_then_interrupt(&s);
    g_assert_cmphex(read_ip(&s), ==, 0x5400);
    g_assert_cmphex(read_reg(&s, 10), ==, 1);
    stub_stop(&s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ia64/gdb/g-packet-size", test_g_packet_size);
    qtest_add_func("ia64/gdb/p-agrees-with-g", test_p_agrees_with_g);
    qtest_add_func("ia64/gdb/general-registers", test_general_registers);
    qtest_add_func("ia64/gdb/floating-point-registers",
                   test_floating_point_registers);
    qtest_add_func("ia64/gdb/predicate-and-branch-registers",
                   test_predicate_and_branch_registers);
    qtest_add_func("ia64/gdb/virtual-registers-are-zero",
                   test_virtual_registers_are_zero);
    qtest_add_func("ia64/gdb/ip-psr-cfm-and-ar",
                   test_ip_psr_cfm_and_application_registers);
    qtest_add_func("ia64/gdb/g-echo-is-stable", test_g_echo_is_stable);
    qtest_add_func("ia64/gdb/no-breakpoint-runs-on",
                   test_no_breakpoint_runs_on);
    qtest_add_func("ia64/gdb/z0-stops-before-the-bundle",
                   test_z0_stops_before_the_bundle);
    for (unsigned slot = 0; slot < 3; slot++) {
        g_autofree char *path = g_strdup_printf("ia64/gdb/z0-slot-%u-stops",
                                                slot);

        qtest_add_data_func(path, GUINT_TO_POINTER(slot), test_z0_slot_stops);
    }
    qtest_add_func("ia64/gdb/z0-slot-step-over", test_z0_slot_step_over);
    qtest_add_func("ia64/gdb/z0-slot-resume-rehits",
                   test_z0_slot_resume_rehits);
    qtest_add_func("ia64/gdb/z0-slot-inserted-while-running",
                   test_z0_slot_inserted_while_running);
    qtest_add_func("ia64/gdb/z0-slot-removed-after-stop",
                   test_z0_slot_removed_after_stop);
    qtest_add_func("ia64/gdb/z0-slot-stop-keeps-group-state",
                   test_z0_slot_stop_keeps_group_state);
    return g_test_run();
}
