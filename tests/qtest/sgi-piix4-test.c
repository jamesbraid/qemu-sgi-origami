/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Visual Workstation PIIX4 on the x-sgi-piix4-test
 * machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "hw/core/registerfields.h"
#include "sgi-migrate.h"
#include "../../hw/i386/sgi/sgi-piix4-regs.h"

#define PIIX "/machine/piix4"
#define UNCLAIMED 0xff

#define BIOS_LOWER    0x1
#define BIOS_EXTENDED 0x2
#define BIOS_1M       0x4
#define BIOS_WRITE    0x8

/* The firmware's power management base; not in the generated file. */
#define PM_BASE PIIX4_PM_BASE
#define GPI     (PM_BASE + A_PIIX4_GPIREG)
#define GPO     (PM_BASE + A_PIIX4_GPOREG)

static char *tmp_dir;
static char *log_path;
static unsigned serial;

static QTestState *start(const char *args)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    return qtest_initf("-machine x-sgi-piix4-test -d unimp,guest_errors "
                       "-D %s %s", log_path, args);
}

/* Configuration mechanism 1 at device 4 of bus 0. */
static void cfg_select(QTestState *qts, int fn, uint8_t reg)
{
    qtest_outl(qts, 0xcf8, 0x80000000 | 4 << 11 | fn << 8 | (reg & 0xfc));
}

static uint8_t cfg_read8(QTestState *qts, int fn, uint8_t reg)
{
    cfg_select(qts, fn, reg);
    return qtest_inb(qts, 0xcfc + (reg & 3));
}

static uint16_t cfg_read16(QTestState *qts, int fn, uint8_t reg)
{
    cfg_select(qts, fn, reg);
    return qtest_inw(qts, 0xcfc + (reg & 2));
}

static uint32_t cfg_read32(QTestState *qts, int fn, uint8_t reg)
{
    cfg_select(qts, fn, reg);
    return qtest_inl(qts, 0xcfc);
}

static void cfg_write8(QTestState *qts, int fn, uint8_t reg, uint8_t val)
{
    cfg_select(qts, fn, reg);
    qtest_outb(qts, 0xcfc + (reg & 3), val);
}

static void cfg_write16(QTestState *qts, int fn, uint8_t reg, uint16_t val)
{
    cfg_select(qts, fn, reg);
    qtest_outw(qts, 0xcfc + (reg & 2), val);
}

static void cfg_write32(QTestState *qts, int fn, uint8_t reg, uint32_t val)
{
    cfg_select(qts, fn, reg);
    qtest_outl(qts, 0xcfc, val);
}

static uint64_t prop_get(QTestState *qts, const char *path, const char *prop)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': %s}}", path, prop);
    uint64_t val = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return val;
}

static uint32_t gpo_lines(QTestState *qts)
{
    return prop_get(qts, "/machine", "x-gpo");
}

static uint32_t bios_lines(QTestState *qts)
{
    return prop_get(qts, "/machine", "x-bios-decode");
}

static void set_gpi(QTestState *qts, uint32_t val)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': %s, 'property': 'gpi-value', "
                             "'value': %u}}", PIIX, val);
}

/* The firmware's way in: the base, then the enable. */
static void enable_pm(QTestState *qts)
{
    cfg_write32(qts, 3, A_PIIX4_F3_PMBA, PM_BASE);
    cfg_write8(qts, 3, A_PIIX4_F3_PMREGMISC, R_PIIX4_F3_PMREGMISC_PMIOSE_MASK);
}

static unsigned board_type(QTestState *qts)
{
    uint32_t pins = qtest_inb(qts, GPI) | qtest_inb(qts, GPI + 1) << 8 |
                    qtest_inb(qts, GPI + 2) << 16;

    return FIELD_EX32(pins, PIIX4_GPIREG, BOARD_ID);
}

static unsigned log_count(const char *needle)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(log_path, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, needle)); p++) {
            n++;
        }
    }
    return n;
}

static void upper_write(QTestState *qts, uint8_t index, uint8_t val)
{
    qtest_outb(qts, A_PIIX4_RTCEI, index);
    qtest_outb(qts, A_PIIX4_RTCED, val);
}

static uint8_t upper_read(QTestState *qts, uint8_t index)
{
    qtest_outb(qts, A_PIIX4_RTCEI, index);
    return qtest_inb(qts, A_PIIX4_RTCED);
}

static void reset_state(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_PMBA), ==, 0x00000001);
    g_assert_cmphex(cfg_read8(qts, 3, A_PIIX4_F3_PMREGMISC), ==, 0);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_SMBBA), ==, 0x00000001);
    g_assert_cmphex(cfg_read8(qts, 3, A_PIIX4_F3_SMBHSTCFG), ==, 0);
    g_assert_cmphex(cfg_read16(qts, 0, A_PIIX4_F0_XBCS), ==, 0x0003);
    g_assert_cmphex(cfg_read32(qts, 0, A_PIIX4_F0_GENCFG), ==, 0);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG), ==, 0x21);
    g_assert_cmphex(gpo_lines(qts), ==, 0x7fffbfff);
    g_assert_cmphex(bios_lines(qts), ==, 0);
    g_assert_cmphex(prop_get(qts, PIIX, "bios-decode"), ==, 0);
    qtest_quit(qts);
}

static void pm_base(void)
{
    QTestState *qts = start("");

    cfg_write32(qts, 3, A_PIIX4_F3_PMBA, 0x0f80);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_PMBA), ==, 0x0f81);
    cfg_write32(qts, 3, A_PIIX4_F3_PMBA, 0xffffffff);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_PMBA), ==, 0x0000ffc1);

    /* The block answers at the base only once the enable bit is set. */
    cfg_write32(qts, 3, A_PIIX4_F3_PMBA, 0x0f80);
    g_assert_cmphex(qtest_inb(qts, GPO + 1), ==, UNCLAIMED);
    cfg_write8(qts, 3, A_PIIX4_F3_PMREGMISC, R_PIIX4_F3_PMREGMISC_PMIOSE_MASK);
    g_assert_cmphex(qtest_inb(qts, GPO), ==, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPO + 1), ==, 0xbf);
    g_assert_cmphex(qtest_inb(qts, GPO + 2), ==, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPO + 3), ==, 0x7f);
    cfg_write32(qts, 3, A_PIIX4_F3_PMBA, 0x1000);
    g_assert_cmphex(qtest_inb(qts, GPO + 1), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, 0x1000 + A_PIIX4_GPOREG + 1), ==, 0xbf);
    cfg_write8(qts, 3, A_PIIX4_F3_PMREGMISC, 0);
    g_assert_cmphex(qtest_inb(qts, 0x1000 + A_PIIX4_GPOREG + 1), ==, UNCLAIMED);

    /* A reset returns the base, the enable and the SMBus window. */
    cfg_write8(qts, 3, A_PIIX4_F3_PMREGMISC, R_PIIX4_F3_PMREGMISC_PMIOSE_MASK);
    cfg_write32(qts, 3, A_PIIX4_F3_SMBBA, 0x1101);
    cfg_write8(qts, 3, A_PIIX4_F3_SMBHSTCFG, 0x09);
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_PMBA), ==, 0x00000001);
    g_assert_cmphex(cfg_read8(qts, 3, A_PIIX4_F3_PMREGMISC), ==, 0);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_SMBBA), ==, 0x00000001);
    g_assert_cmphex(cfg_read8(qts, 3, A_PIIX4_F3_SMBHSTCFG), ==, 0);
    g_assert_cmphex(qtest_inb(qts, 0x1000 + A_PIIX4_GPOREG + 1), ==, UNCLAIMED);
    qtest_quit(qts);
}

static void smbus_base(void)
{
    QTestState *qts = start("");

    /* The PROM writes 0xfd0; bits 31:16 and 3:0 are read only. */
    cfg_write32(qts, 3, A_PIIX4_F3_SMBBA, PIIX4_SMB_BASE);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_SMBBA), ==,
                    PIIX4_SMB_BASE | 1);
    cfg_write32(qts, 3, A_PIIX4_F3_SMBBA, 0xffffffff);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_SMBBA), ==, 0x0000fff1);
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_SMBBA), ==, 0x00000001);
    qtest_quit(qts);
}

static void pm_interrupt_pin(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(cfg_read8(qts, 3, A_PIIX4_F3_INTPN), ==, 0);
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read8(qts, 3, A_PIIX4_F3_INTPN), ==, 0);
    qtest_quit(qts);
}

static void gpi(void)
{
    QTestState *qts = start("-global sgi-piix4-isa.gpi-value=0x00fc8125");

    enable_pm(qts);
    /* GPI23 and GPI22 are reserved. GPI8 is THRM# until GENCFG bit 23. */
    g_assert_cmphex(qtest_inb(qts, GPI), ==, 0x25);
    g_assert_cmphex(qtest_inb(qts, GPI + 1), ==, 0x80);
    g_assert_cmphex(qtest_inb(qts, GPI + 2), ==, 0x3c);
    set_gpi(qts, 0x00040004);
    g_assert_cmphex(qtest_inb(qts, GPI), ==, 0x04);
    g_assert_cmphex(qtest_inb(qts, GPI + 2), ==, 0x04);

    /* GENCFG bit 23 makes GPI8 an input, bits 8 and 0 take GPI2 and GPI0. */
    set_gpi(qts, 0x00fc8125);
    cfg_write8(qts, 0, A_PIIX4_F0_GENCFG + 2,
               R_PIIX4_F0_GENCFG_THRM_GPI8_MASK >> 16);
    g_assert_cmphex(qtest_inb(qts, GPI + 1), ==, 0x81);
    cfg_write8(qts, 0, A_PIIX4_F0_GENCFG + 1,
               R_PIIX4_F0_GENCFG_REQA_SEL_MASK >> 8);
    g_assert_cmphex(qtest_inb(qts, GPI), ==, 0x21);
    cfg_write8(qts, 0, A_PIIX4_F0_GENCFG, R_PIIX4_F0_GENCFG_ISA_MODE_MASK);
    g_assert_cmphex(qtest_inb(qts, GPI), ==, 0x20);
    /* XBCS bit 8 takes GPI5 for the I/O APIC request. */
    cfg_write16(qts, 0, A_PIIX4_F0_XBCS, R_PIIX4_F0_XBCS_APIC_CS_MASK | 0x0003);
    g_assert_cmphex(qtest_inb(qts, GPI), ==, 0x00);

    /* A reset puts the pin selects back. */
    qtest_system_reset(qts);
    enable_pm(qts);
    g_assert_cmphex(qtest_inb(qts, GPI), ==, 0x25);

    /* GPIREG takes byte reads only and no writes. */
    qtest_outb(qts, GPI + 2, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPI + 2), ==, 0x3c);
    g_assert_cmpuint(log_count("sgi-piix4-isa: write to read-only GPIREG"),
                     ==, 1);
    g_assert_cmphex(qtest_inb(qts, GPI + 3), ==, 0);
    g_assert_cmpuint(log_count("sgi-piix4-isa: read of the unlisted"), ==, 1);
    /* A wider read is two byte reads. */
    g_assert_cmphex(qtest_inw(qts, GPI), ==, 0x8025);
    qtest_quit(qts);
}

static void gpo(void)
{
    QTestState *qts = start("");

    enable_pm(qts);
    g_assert_cmphex(gpo_lines(qts), ==, 0x7fffbfff);
    qtest_outb(qts, GPO + 3, 0x6f);
    g_assert_cmphex(qtest_inb(qts, GPO + 3), ==, 0x6f);
    g_assert_cmphex(gpo_lines(qts), ==, 0x6fffbfff);
    qtest_outb(qts, GPO + 1, 0x40);
    g_assert_cmphex(gpo_lines(qts), ==, 0x6fff40ff);
    qtest_outb(qts, GPO, 0);
    g_assert_cmphex(gpo_lines(qts), ==, 0x6fff4000);
    /* Bit 31 is reserved. */
    qtest_outb(qts, GPO + 3, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPO + 3), ==, 0x7f);
    g_assert_cmphex(gpo_lines(qts), ==, 0x7fff4000);
    /* A wider write is two byte writes. */
    qtest_outw(qts, GPO, 0x1234);
    g_assert_cmphex(gpo_lines(qts), ==, 0x7fff1234);

    qtest_system_reset(qts);
    enable_pm(qts);
    g_assert_cmphex(qtest_inb(qts, GPO + 1), ==, 0xbf);
    g_assert_cmphex(gpo_lines(qts), ==, 0x7fffbfff);
    qtest_quit(qts);
}

static void firmware_writes(void)
{
    QTestState *qts = start("-global sgi-piix4-isa.gpi-value=0x40000");
    static const struct { uint8_t reg, val; } writes[] = {
        { A_PIIX4_F0_PCICMD, 0x0f }, { A_PIIX4_F0_XBCS, 0xf4 },
            { A_PIIX4_F0_PIRQRC, 0x09 },
        { A_PIIX4_F0_TOM, 0xf2 }, { A_PIIX4_F0_MBDMA, 0x0c },
            { A_PIIX4_F0_MBDMA + 1, 0x0c },
        { A_PIIX4_F0_GENCFG, 0x4d }, { A_PIIX4_F0_GENCFG + 3, 0x60 },
        { A_PIIX4_F0_RTCCFG, 0x25 },
    };

    for (int i = 0; i < ARRAY_SIZE(writes); i++) {
        cfg_write8(qts, 0, writes[i].reg, writes[i].val);
    }
    /* GENCFG bits 3:2 are strap status, so 0x4d reads back as 0x41. */
    g_assert_cmphex(cfg_read32(qts, 0, A_PIIX4_F0_GENCFG), ==, 0x60000041);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_XBCS), ==, 0xf4);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG), ==, 0x25);
    enable_pm(qts);
    g_assert_cmphex(cfg_read32(qts, 3, A_PIIX4_F3_PMBA), ==, 0x0f81);
    /* Board type 1 is GPI18 alone. */
    g_assert_cmpuint(board_type(qts), ==, 1);
    g_assert_cmphex(bios_lines(qts), ==, BIOS_LOWER | BIOS_EXTENDED |
                    BIOS_WRITE);
    /* The firmware's bit 6 of GENCFG and bits 5 and 4 of XBCS. */
    g_assert_cmpuint(log_count("sgi-piix4-isa: GENCFG"), ==, 1);
    g_assert_cmpuint(log_count("sgi-piix4-isa: XBCS"), ==, 1);
    qtest_quit(qts);
}

static void gencfg(void)
{
    QTestState *qts = start("");

    cfg_write32(qts, 0, A_PIIX4_F0_GENCFG, 0xffffffff);
    g_assert_cmphex(cfg_read32(qts, 0, A_PIIX4_F0_GENCFG), ==, 0xfbffdf73);
    cfg_write32(qts, 0, A_PIIX4_F0_GENCFG, 0);
    g_assert_cmphex(cfg_read32(qts, 0, A_PIIX4_F0_GENCFG), ==, 0);
    qtest_system_reset(qts);
    cfg_write32(qts, 0, A_PIIX4_F0_GENCFG, 0x100);
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read32(qts, 0, A_PIIX4_F0_GENCFG), ==, 0);
    qtest_quit(qts);
}

static void upper_bank(void)
{
    QTestState *qts = start("");

    /* With RTCCFG bit 2 clear the ports belong to no one. */
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCED), ==, UNCLAIMED);
    upper_write(qts, 0x10, 0x11);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG), ==, 0x21);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    g_assert_cmphex(upper_read(qts, 0x10), ==, 0);
    upper_write(qts, 0x10, 0xa5);
    upper_write(qts, 0x7f, 0x5a);
    g_assert_cmphex(upper_read(qts, 0x10), ==, 0xa5);
    g_assert_cmphex(upper_read(qts, 0x7f), ==, 0x5a);
    /* Bit 7 of the index is reserved, and the index port reads all ones. */
    g_assert_cmphex(upper_read(qts, 0xff), ==, 0x5a);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0xff);
    /* A word access is the index then the data. */
    qtest_outw(qts, A_PIIX4_RTCEI, 0x3c11);
    g_assert_cmphex(upper_read(qts, 0x11), ==, 0x3c);

    /* The two banks are separate, and the lower one is the clock's. */
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    qtest_outb(qts, A_PIIX4_RTCD, 0x33);
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCD), ==, 0x33);
    g_assert_cmphex(upper_read(qts, 0x10), ==, 0xa5);

    /* Switching the bank out and in keeps it, and ignores accesses. */
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x21);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCED), ==, UNCLAIMED);
    upper_write(qts, 0x10, 0x99);
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCD), ==, 0x33);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    g_assert_cmphex(upper_read(qts, 0x10), ==, 0xa5);

    /* A reset switches it out and keeps what it holds. */
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG), ==, 0x21);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCED), ==, UNCLAIMED);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    g_assert_cmphex(upper_read(qts, 0x7f), ==, 0x5a);
    qtest_quit(qts);
}

static void nmi_alias(void)
{
    QTestState *qts = start("");

    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    /* Bit 7 of the extended index follows the NMI disable of port 0x70. */
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0xff);
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0x7f);
    qtest_outb(qts, A_PIIX4_RTCEI, 0xff);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0x7f);
    qtest_outb(qts, A_PIIX4_RTCI, 0x90);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0xff);
    /* The clock behind port 0x70 still answers. */
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    qtest_outb(qts, A_PIIX4_RTCD, 0x33);
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCD), ==, 0x33);
    qtest_system_reset(qts);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0xff);
    qtest_quit(qts);
}

static void rtccfg_bits(void)
{
    QTestState *qts = start("");

    /* Bits 7, 6 and 1 are reserved. */
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0xff);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG), ==, 0x3d);
    g_assert_cmpuint(log_count("sgi-piix4-isa: RTCCFG lock"), ==, 1);
    g_assert_cmpuint(log_count("sgi-piix4-isa: RTCCFG bit 0"), ==, 0);
    qtest_quit(qts);
}

static void lower_write(QTestState *qts, uint8_t index, uint8_t val)
{
    qtest_outb(qts, A_PIIX4_RTCI, index);
    qtest_outb(qts, A_PIIX4_RTCD, val);
}

static uint8_t lower_read(QTestState *qts, uint8_t index)
{
    qtest_outb(qts, A_PIIX4_RTCI, index);
    return qtest_inb(qts, A_PIIX4_RTCD);
}

/* RTCCFG bit 0 clear sends ports 0x70 and 0x71 to the ISA bus. */
static void rtc_enable(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG) &
                    R_PIIX4_F0_RTCCFG_RTC_EN_MASK, ==, 1);
    lower_write(qts, 0x20, 0x44);
    g_assert_cmphex(lower_read(qts, 0x20), ==, 0x44);

    qtest_outb(qts, A_PIIX4_RTCI, 0x90);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x24);
    qtest_outb(qts, A_PIIX4_RTCI, 0x20);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCD), ==, UNCLAIMED);
    qtest_outb(qts, A_PIIX4_RTCD, 0x55);
    /* The NMI disable latch is behind the same port, and stays set. */
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0xff);
    qtest_outb(qts, A_PIIX4_RTCI, 0x10);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCEI), ==, 0xff);
    qtest_outb(qts, A_PIIX4_RTCEI, 0x05);
    qtest_outb(qts, A_PIIX4_RTCED, 0x66);
    g_assert_cmphex(qtest_inb(qts, A_PIIX4_RTCED), ==, 0x66);

    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    g_assert_cmphex(lower_read(qts, 0x20), ==, 0x44);
    g_assert_cmphex(upper_read(qts, 0x05), ==, 0x66);

    /* A reset after the firmware's clear connects the ports again. */
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x24);
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read8(qts, 0, A_PIIX4_F0_RTCCFG), ==, 0x21);
    g_assert_cmphex(lower_read(qts, 0x20), ==, 0x44);
    qtest_quit(qts);
}

static void bios_decode(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(cfg_read16(qts, 0, A_PIIX4_F0_XBCS), ==, 0x0003);
    cfg_write8(qts, 0, A_PIIX4_F0_XBCS, 0xf4);
    g_assert_cmphex(cfg_read16(qts, 0, A_PIIX4_F0_XBCS), ==, 0x00f4);
    g_assert_cmphex(prop_get(qts, PIIX, "bios-decode"), ==,
                    BIOS_LOWER | BIOS_EXTENDED | BIOS_WRITE);
    g_assert_cmphex(bios_lines(qts), ==,
                    BIOS_LOWER | BIOS_EXTENDED | BIOS_WRITE);
    /* Bits 15 to 11 are reserved. Bit 9 takes the 1-Meg extended region. */
    cfg_write16(qts, 0, A_PIIX4_F0_XBCS, 0xfaf4);
    g_assert_cmphex(cfg_read16(qts, 0, A_PIIX4_F0_XBCS), ==, 0x02f4);
    g_assert_cmphex(bios_lines(qts), ==, BIOS_LOWER | BIOS_EXTENDED |
                    BIOS_1M | BIOS_WRITE);
    cfg_write16(qts, 0, A_PIIX4_F0_XBCS, 0x0003);
    g_assert_cmphex(prop_get(qts, PIIX, "bios-decode"), ==, 0);
    g_assert_cmphex(bios_lines(qts), ==, 0);

    /* A reset takes the decode back to the top 64 KiB alone. */
    cfg_write8(qts, 0, A_PIIX4_F0_XBCS, 0xc4);
    g_assert_cmphex(bios_lines(qts), ==, BIOS_LOWER | BIOS_EXTENDED |
                    BIOS_WRITE);
    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read16(qts, 0, A_PIIX4_F0_XBCS), ==, 0x0003);
    g_assert_cmphex(prop_get(qts, PIIX, "bios-decode"), ==, 0);
    g_assert_cmphex(bios_lines(qts), ==, 0);
    qtest_quit(qts);
}

static void backed_bank(void)
{
    g_autofree char *file = g_strdup_printf("%s/ram", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-drive if=none,id=ram,file=%s,format=raw "
        "-global sgi-piix4-isa.drive=ram", file);
    g_autofree char *contents = NULL;
    char zeros[128] = { 0 };
    QTestState *qts;

    g_assert_true(g_file_set_contents(file, zeros, 128, NULL));
    qts = start(args);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    upper_write(qts, 5, 0xc3);
    upper_write(qts, 0x7f, 0x3e);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(file, &contents, NULL, NULL));
    g_assert_cmphex((uint8_t)contents[5], ==, 0xc3);
    g_assert_cmphex((uint8_t)contents[0x7f], ==, 0x3e);

    qts = start(args);
    cfg_write8(qts, 0, A_PIIX4_F0_RTCCFG, 0x25);
    g_assert_cmphex(upper_read(qts, 5), ==, 0xc3);
    g_assert_cmphex(upper_read(qts, 0x7f), ==, 0x3e);
    qtest_quit(qts);
    unlink(file);
}

static void migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    const char *args = "-global sgi-piix4-isa.gpi-value=0x40000";
    QTestState *from = start(args);
    QTestState *to = start("-incoming defer "
                           "-global sgi-piix4-isa.gpi-value=0x40000");

    enable_pm(from);
    cfg_write8(from, 0, A_PIIX4_F0_XBCS, 0xf4);
    cfg_write8(from, 0, A_PIIX4_F0_RTCCFG, 0x25);
    cfg_write8(from, 0, A_PIIX4_F0_GENCFG, 0x01);
    upper_write(from, 0x20, 0x77);
    upper_write(from, 0x21, 0x88);
    qtest_outb(from, A_PIIX4_RTCEI, 0x20);
    qtest_outb(from, GPO + 3, 0x6f);
    lower_write(from, 0x10, 0x66);
    /* The firmware's clear of bit 0 is in force when the machine stops. */
    cfg_write8(from, 0, A_PIIX4_F0_RTCCFG, 0x24);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(cfg_read32(to, 3, A_PIIX4_F3_PMBA), ==, 0x0f81);
    g_assert_cmphex(cfg_read8(to, 0, A_PIIX4_F0_RTCCFG), ==, 0x24);
    g_assert_cmphex(qtest_inb(to, GPI + 2), ==, 0x04);
    g_assert_cmphex(qtest_inb(to, GPO + 3), ==, 0x6f);
    g_assert_cmphex(gpo_lines(to), ==, 0x6fffbfff);
    g_assert_cmphex(prop_get(to, PIIX, "bios-decode"), ==,
                    BIOS_LOWER | BIOS_EXTENDED | BIOS_WRITE);
    g_assert_cmphex(bios_lines(to), ==,
                    BIOS_LOWER | BIOS_EXTENDED | BIOS_WRITE);
    /* The index survives, and so does the bank behind its enable. */
    g_assert_cmphex(qtest_inb(to, A_PIIX4_RTCED), ==, 0x77);
    g_assert_cmphex(qtest_inb(to, A_PIIX4_RTCEI), ==, 0x7f);
    g_assert_cmphex(upper_read(to, 0x21), ==, 0x88);
    g_assert_cmphex(lower_read(to, 0x10), ==, UNCLAIMED);
    cfg_write8(to, 0, A_PIIX4_F0_RTCCFG, 0x21);
    g_assert_cmphex(qtest_inb(to, A_PIIX4_RTCED), ==, UNCLAIMED);
    g_assert_cmphex(lower_read(to, 0x10), ==, 0x66);
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-piix4-test-XXXXXX", NULL);
    qtest_add_func("/sgi-piix4/reset-state", reset_state);
    qtest_add_func("/sgi-piix4/pm-base", pm_base);
    qtest_add_func("/sgi-piix4/smbus-base", smbus_base);
    qtest_add_func("/sgi-piix4/pm-interrupt-pin", pm_interrupt_pin);
    qtest_add_func("/sgi-piix4/gpi", gpi);
    qtest_add_func("/sgi-piix4/gpo", gpo);
    qtest_add_func("/sgi-piix4/firmware-writes", firmware_writes);
    qtest_add_func("/sgi-piix4/gencfg", gencfg);
    qtest_add_func("/sgi-piix4/upper-bank", upper_bank);
    qtest_add_func("/sgi-piix4/nmi-alias", nmi_alias);
    qtest_add_func("/sgi-piix4/rtccfg-bits", rtccfg_bits);
    qtest_add_func("/sgi-piix4/rtc-enable", rtc_enable);
    qtest_add_func("/sgi-piix4/bios-decode", bios_decode);
    qtest_add_func("/sgi-piix4/backed-bank", backed_bank);
    qtest_add_func("/sgi-piix4/migration", migration);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
