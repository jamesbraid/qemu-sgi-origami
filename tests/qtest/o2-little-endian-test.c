/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * A little-endian O2 CPU runs a flash image that touches the board's devices.
 * The expected values are the model's rule, not a hardware observation.
 */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sn0-user-image.h"
#include "sgi-wait.h"

#define ENTRY        0x800
#define STATE_PHYS   0x3000
#define FULL_RAM     0x40000000u
#define STATE_GUEST  SN0_KSEG1(STATE_PHYS)
#define HDR_CONFIG   0x00
#define HDR_DONE     0x18
#define PROBE_BASE   0x40
#define PROBE_STRIDE 16
#define DONE_MAGIC   0x600d600dU
#define RESET_FLAG   0x20
#define SENTINEL     UINT64_C(0xbad0bad0bad0bad0)
#define FLASH_SIZE   524288
#define FLASH_DATA   0x1ff8
#define FLASH_VADDR  (SN0_IMAGE_BASE + FLASH_DATA)
#define RAM_STORE    0x1000
#define MACE_PHYS    0x1f000000u
#define PIO_BAR      0x1000u
#define AIC_MEM_VIEW 0x1a000000u

#define OPC_LBU  0x24
#define OPC_LHU  0x25
#define OPC_LWU  0x27
#define OPC_LD   0x37
#define OPC_SB   0x28
#define OPC_SH   0x29
#define OPC_SW   0x2b
#define OPC_SD   0x3f

#define CRIME 0xb4000000u
#define GBE   0xb6000000u
#define MACE  0xbf000000u
#define UART  (MACE + 0x390000)
#define PCI_IO (0xb8000000u + PIO_BAR)
#define FAULT UINT64_C(0xfa17fa17fa17fa17)

typedef struct Probe {
    const char *name;
    uint32_t addr;
    unsigned size;
    bool store;
    uint64_t be, le;            /* the CPU's read, or the constant it stores */
} Probe;

#define LD(n, a, s, b, l) { n, a, s, false, b, l }
#define ST(n, a, s, b, l) { n, a, s, true, b, l }

static const Probe probes[] = {
    /* CRIME takes doublewords; it answers a word read from its lane. */
    LD("crime id ld", CRIME, 8,
       UINT64_C(0xb1), UINT64_C(0xb100000000000000)),
    LD("crime control ld", CRIME + 8, 8,
       UINT64_C(0x120), UINT64_C(0x2000000000000000)),
    LD("crime id low lwu", CRIME + 4, 4, 0xb1, 0xb1000000),
    /* MACE: 64-bit identity block and 32-bit PCI host bridge. */
    LD("mace id ld", MACE + 0x310008, 8,
       UINT64_C(0x20), UINT64_C(0x2000000000000000)),
    LD("mace pci revision lw", MACE + 0x08000c, 4, 1, 0x01000000),
    ST("mace pci addr sw device 1", MACE + 0x080cf8, 4, 0x800, 0x00080000),
    LD("mace pci data lwu", MACE + 0x080cfc, 4,
       0x80789004, 0x04907880),
    LD("mace pci data lbu", MACE + 0x080cfc, 1, 0x80, 0x80),
    LD("mace pci data +3 lbu", MACE + 0x080cff, 1, 0x04, 0x04),
    /*
     * The PCI I/O window and an AIC-7880 port, which takes bytes only: the
     * lane of a store differs, and a wide access is refused for both CPUs.
     */
    ST("pci io +0x23 sb", PCI_IO + 0x23, 1, 0x5a, 0x5a),
    LD("pci io +0x23 lbu", PCI_IO + 0x23, 1, 0x5a, 0x5a),
    LD("pci io lhu", PCI_IO + 0x20, 2, FAULT, FAULT),
    LD("pci io lwu", PCI_IO + 0x20, 4, FAULT, FAULT),
    /* The UART gets a wide store as bytes in the CPU's order. */
    ST("mace ring-base sd 0", MACE + 0x310000, 8, 0, 0),
    ST("uart sb O", UART, 1, 'O', 'O'),
    ST("uart sb K", UART, 1, 'K', 'K'),
    ST("uart sw 0x44434241", UART, 4, 0x44434241, 0x44434241),
    /* Flash holds bytes 01 to 08. */
    LD("flash ld", FLASH_VADDR, 8,
       UINT64_C(0x0102030405060708), UINT64_C(0x0807060504030201)),
    LD("flash lwu", FLASH_VADDR, 4, 0x01020304, 0x04030201),
    LD("flash lhu", FLASH_VADDR + 6, 2, 0x0708, 0x0807),
    LD("flash lbu", FLASH_VADDR + 7, 1, 0x08, 0x08),
    /* RAM ends up with bytes 01 to 08 for each CPU's own constant. */
    ST("ram sd", SN0_KSEG1(STATE_PHYS + RAM_STORE), 8,
       UINT64_C(0x0102030405060708), UINT64_C(0x0807060504030201)),
};
#define NPROBES ARRAY_SIZE(probes)

typedef struct Result {
    uint64_t config;
    uint64_t value[NPROBES], faults[NPROBES];
    uint8_t ram[8];
    uint8_t aic_port[4];
    char uart[32];
} Result;

static unsigned load_opc(unsigned size)
{
    return size == 8 ? OPC_LD : size == 4 ? OPC_LWU :
           size == 2 ? OPC_LHU : OPC_LBU;
}

static unsigned store_opc(unsigned size)
{
    return size == 8 ? OPC_SD : size == 4 ? OPC_SW :
           size == 2 ? OPC_SH : OPC_SB;
}

static void finish_image(SN0Image *p, bool little_endian);

static void emit_start(SN0Image *p)
{
    unsigned int jump = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);

    sn0_patch_branch(p, jump, ENTRY);

    /* General exception: count it and step over the faulting access. */
    p->pos = SN0_VEC_GENERAL;
    sn0_emit_mfc0(p, SN0_R_K0, SN0_CP0_EPC);
    sn0_emit_nop(p);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_K0, SN0_R_K0, 4);
    sn0_emit_mtc0(p, SN0_R_K0, SN0_CP0_EPC);
    sn0_emit_i(p, SN0_OPC_ADDIU, 18, 18, 1);
    sn0_emit_eret(p);

    p->pos = ENTRY;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li(p, SN0_R_S0, STATE_GUEST);
    sn0_emit_li64(p, 17, SENTINEL);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, 18, 0);
    sn0_emit_mfc0(p, SN0_R_T0, 16);
    sn0_emit_nop(p);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, HDR_CONFIG);
}

static void build_image(SN0Image *p, bool little_endian)
{
    emit_start(p);

    for (unsigned i = 0; i < NPROBES; i++) {
        unsigned off = PROBE_BASE + i * PROBE_STRIDE;

        sn0_emit_li(p, SN0_R_A0, probes[i].addr);
        sn0_emit_or(p, SN0_R_V0, 17, 0);
        if (probes[i].store) {
            sn0_emit_li64(p, SN0_R_A1,
                          little_endian ? probes[i].le : probes[i].be);
            sn0_emit_i(p, store_opc(probes[i].size), SN0_R_A0, SN0_R_A1, 0);
        } else {
            sn0_emit_i(p, load_opc(probes[i].size), SN0_R_A0, SN0_R_V0, 0);
        }
        sn0_emit_nop(p);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_V0, off);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, 18, off + 8);
    }
    sn0_emit_li(p, SN0_R_T0, DONE_MAGIC);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, HDR_DONE);
    sn0_emit_park(p);

    finish_image(p, little_endian);
}

/* The words are emitted big-endian; the flash holds them little-endian. */
static void finish_image(SN0Image *p, bool little_endian)
{
    g_assert_cmpuint(p->pos, <, FLASH_DATA);
    if (little_endian) {
        for (unsigned i = 0; i < FLASH_DATA; i += 4) {
            stl_le_p(p->bytes + i, ldl_be_p(p->bytes + i));
        }
    }
    for (unsigned i = 0; i < 8; i++) {
        p->bytes[FLASH_DATA + i] = i + 1;
    }
}

static char *write_flash(const SN0Image *p)
{
    g_autofree uint8_t *flash = g_malloc(FLASH_SIZE);
    char *path = NULL;
    int fd = g_file_open_tmp("o2-le-XXXXXX", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    memset(flash, 238, FLASH_SIZE);
    memcpy(flash, p->bytes, sizeof(p->bytes));
    g_assert_cmpint(write(fd, flash, FLASH_SIZE), ==, FLASH_SIZE);
    close(fd);
    return path;
}

static void run_case(bool little_endian, Result *r)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    g_autofree char *serial = NULL;
    g_autofree char *text = NULL;
    uint8_t raw[PROBE_BASE + NPROBES * PROBE_STRIDE];
    QTestState *qts;
    SgiWait wait;
    int fd;

    build_image(image, little_endian);
    path = write_flash(image);
    fd = g_file_open_tmp("o2-le-serial-XXXXXX", &serial, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-M o2,register-test-profile=on,password-clear-input=0,"
                      "rom-image=%s,rom-size=524288,rom-offset=0,"
                      "rom-pad-byte=238 -cpu R10000 -m 64M -nodefaults "
                      "-serial file:%s -accel tcg,thread=single -S %s",
                      path, serial,
                      little_endian ? "-global mips64-cpu.big-endian=off" : "");
    unlink(path);
    /* Open the first AIC-7880's I/O and memory BARs, as firmware would. */
    qtest_writel(qts, MACE_PHYS + 0x080cf8, 1u << 11 | 0x10);
    qtest_writel(qts, MACE_PHYS + 0x080cfc, PIO_BAR);
    qtest_writel(qts, MACE_PHYS + 0x080cf8, 1u << 11 | 0x14);
    qtest_writel(qts, MACE_PHYS + 0x080cfc, 0x80000000);
    qtest_writel(qts, MACE_PHYS + 0x080cf8, 1u << 11 | 0x04);
    qtest_writel(qts, MACE_PHYS + 0x080cfc, 3);
    qtest_writel(qts, MACE_PHYS + 0x080cf8, 0);
    qtest_memset(qts, FULL_RAM + STATE_PHYS, 0, sizeof(raw));
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    sgi_wait_start(&wait, "probe image done");
    while (!qtest_readl(qts, FULL_RAM + STATE_PHYS + HDR_DONE) &&
           !qtest_readl(qts, FULL_RAM + STATE_PHYS + HDR_DONE + 4)) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_memread(qts, FULL_RAM + STATE_PHYS, raw, sizeof(raw));
    qtest_memread(qts, FULL_RAM + STATE_PHYS + RAM_STORE, r->ram, 8);
    /* The memory window's lanes do not depend on the CPU: port p is p ^ 3. */
    for (unsigned port = 0; port < 4; port++) {
        r->aic_port[port] =
            qtest_readb(qts, AIC_MEM_VIEW + ((0x20 + port) ^ 3));
    }
    qtest_quit(qts);

#define Q(off) (little_endian ? ldq_le_p(raw + (off)) : ldq_be_p(raw + (off)))
    r->config = Q(HDR_CONFIG);
    for (unsigned i = 0; i < NPROBES; i++) {
        r->value[i] = Q(PROBE_BASE + i * PROBE_STRIDE);
        r->faults[i] = Q(PROBE_BASE + i * PROBE_STRIDE + 8);
    }
#undef Q
    g_assert(g_file_get_contents(serial, &text, NULL, NULL));
    g_snprintf(r->uart, sizeof(r->uart), "%s", text);
    unlink(serial);
}

/* The GBE read the CRIME page proposes; GBE needs the banked profile. */
static void test_gbe_device_id(void)
{
    SN0Image *image = g_new0(SN0Image, 1);
    uint8_t raw[8];
    QTestState *qts;
    SgiWait wait;
    g_autofree char *path = NULL;
    int fd = g_file_open_tmp("o2-le-probe-XXXXXX", &path, NULL);
    static const uint8_t rom[4];

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, rom, sizeof(rom)), ==, sizeof(rom));
    close(fd);
    sn0_emit_li(image, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(image, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li(image, SN0_R_S0, STATE_GUEST);
    sn0_emit_li(image, SN0_R_A0, GBE + 0x14);
    sn0_emit_i(image, OPC_LWU, SN0_R_A0, SN0_R_T2, 0);
    sn0_emit_nop(image);
    sn0_emit_i(image, SN0_OPC_SD, SN0_R_S0, SN0_R_T2, 8);
    sn0_emit_li(image, SN0_R_T0, DONE_MAGIC);
    sn0_emit_i(image, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, HDR_DONE);
    sn0_emit_park(image);
    for (int little_endian = 0; little_endian < 2; little_endian++) {
        uint8_t code[sizeof(image->bytes)];

        memcpy(code, image->bytes, image->pos);
        for (unsigned i = 0; little_endian && i < image->pos; i += 4) {
            stl_le_p(code + i, ldl_be_p(image->bytes + i));
        }
        qts = qtest_initf("-M o2,register-test-profile=on,"
                          "bank-profile=8x128m-synthetic,"
                          "reset-low-ram-approx=on,functional-memory-transfer=on,"
                          "prom-private-window=on,prom-sb64-reset=on,"
                          "gbe11-registers=on,password-clear-input=0,"
                          "rom-image=%s,rom-size=524288,rom-offset=0,"
                          "rom-pad-byte=238 -cpu R10000 -m 1G -nodefaults "
                          "-accel tcg,thread=single -S "
                          "-device loader,addr=0xffffffffa0002000,cpu-num=0 %s",
                          path, little_endian ?
                          "-global mips64-cpu.big-endian=off" : "");
        qtest_memwrite(qts, 0x2000, code, image->pos);
        qtest_memset(qts, FULL_RAM + STATE_PHYS, 0, 0x20);
        qtest_qmp_assert_success(qts, "{'execute':'cont'}");
        sgi_wait_start(&wait, "probe values");
        while (!qtest_readl(qts, FULL_RAM + STATE_PHYS + HDR_DONE) &&
               !qtest_readl(qts, FULL_RAM + STATE_PHYS + HDR_DONE + 4)) {
            sgi_wait_pause(&wait, 1000);
        }
        qtest_qmp_assert_success(qts, "{'execute':'stop'}");
        qtest_memread(qts, FULL_RAM + STATE_PHYS + 8, raw, sizeof(raw));
        qtest_quit(qts);
        if (little_endian) {
            g_assert_cmphex(ldq_le_p(raw), ==, 0x66060000);
        } else {
            g_assert_cmphex(ldq_be_p(raw), ==, 0x666);
        }
    }
    unlink(path);
    g_free(image);
}

/*
 * A lone bit-11 store from a little-endian CPU; a RAM flag survives the
 * reset and tells the second pass from the first.
 */
static void build_cold_reset_image(SN0Image *p)
{
    unsigned int again;

    emit_start(p);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T0, RESET_FLAG);
    sn0_emit_nop(p);
    again = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, RESET_FLAG);
    sn0_emit_li(p, SN0_R_A0, CRIME + 8);
    sn0_emit_li64(p, SN0_R_T1, UINT64_C(1) << (11 + 40));
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_A0, SN0_R_T1, 0);
    sn0_emit_nop(p);
    sn0_emit_park(p);
    sn0_patch_branch(p, again, p->pos);
    sn0_emit_li(p, SN0_R_T0, DONE_MAGIC);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T0, HDR_DONE);
    sn0_emit_park(p);
    finish_image(p, true);
}

static void test_cold_reset(void)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;
    SgiWait wait;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    build_cold_reset_image(image);
    path = write_flash(image);
    qts = qtest_initf("-M o2,register-test-profile=on,password-clear-input=0,"
                      "rom-image=%s,rom-size=524288,rom-offset=0,"
                      "rom-pad-byte=238 -cpu R10000 -m 64M -nodefaults "
                      "-accel tcg,thread=single -S "
                      "-global mips64-cpu.big-endian=off", path);
    unlink(path);
    qtest_memset(qts, FULL_RAM + STATE_PHYS, 0, 0x100);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    /* Only a second pass of the image, after the reset, sets the magic. */
    sgi_wait_start(&wait, "image restarted by the cold reset");
    while (!qtest_readl(qts, FULL_RAM + STATE_PHYS + HDR_DONE) &&
           !qtest_readl(qts, FULL_RAM + STATE_PHYS + HDR_DONE + 4)) {
        sgi_wait_pause(&wait, 1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    qtest_quit(qts);
}

static void check(const Result *r, bool little_endian)
{
    g_assert_cmpuint(!!(r->config & BIT(15)), ==, !little_endian);
    for (unsigned i = 0; i < NPROBES; i++) {
        const Probe *probe = &probes[i];
        uint64_t want = little_endian ? probe->le : probe->be;
        bool fault = r->faults[i] != (i ? r->faults[i - 1] : 0);

        if (probe->store) {
            continue;
        }
        if (want == FAULT) {
            g_assert_true(fault);
            continue;
        }
        g_assert_false(fault);
        g_assert_cmphex(r->value[i], ==, want);
    }
    /* Both CPUs leave bytes 01 to 08 in RAM. */
    for (unsigned i = 0; i < 8; i++) {
        g_assert_cmphex(r->ram[i], ==, i + 1);
    }
    g_assert_cmpstr(r->uart, ==, little_endian ? "OKABCD" : "OKDCBA");
    /* The byte store at +0x23 reached port 0x23, or 0x20 for big-endian. */
    g_assert_cmphex(r->aic_port[3], ==, little_endian ? 0x5a : 0);
    g_assert_cmphex(r->aic_port[0], ==, little_endian ? 0 : 0x5a);
}

static void test_cpu_driven(void)
{
    Result *be = g_new0(Result, 1), *le = g_new0(Result, 1);

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    run_case(false, be);
    run_case(true, le);
    check(be, false);
    check(le, true);
    g_free(be);
    g_free(le);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/o2/little-endian/cpu-driven", test_cpu_driven);
    qtest_add_func("/o2/little-endian/gbe-device-id", test_gbe_device_id);
    qtest_add_func("/o2/little-endian/cold-reset", test_cold_reset);
    return g_test_run();
}
