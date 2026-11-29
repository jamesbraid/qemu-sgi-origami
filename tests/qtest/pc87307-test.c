/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the PC87307 Super I/O on the x-pc87307-test machine.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "hw/core/registerfields.h"
#include "sgi-migrate.h"
#include "../../hw/i386/sgi/pc87307-regs.h"

#define CFG_BASE  PC87307_CFG_INDEX_PORT
#define CFG_INDEX (CFG_BASE + A_PC87307_CFG_INDEX)
#define CFG_DATA  (CFG_BASE + A_PC87307_CFG_DATA)
#define SIO "/machine/sio"
#define UNCLAIMED 0xff

enum { KBC, MOUSE, RTC, FDC, PARALLEL, UART2, UART1, GPIO, PM };

/* Every logical device has these; ld0's names stand for all. */
#define R_ACT  A_PC87307_LD0_ACTIVATE
#define R_B0H  A_PC87307_LD0_BASE_MSB
#define R_B0L  A_PC87307_LD0_BASE_LSB
#define R_B1L  A_PC87307_LD0_CMD_BASE_LSB
#define R_IRQ  A_PC87307_LD0_IRQ
#define R_TYPE A_PC87307_LD0_IRQ_TYPE
#define R_DMA0 A_PC87307_LD0_DMA0
#define R_F0   A_PC87307_LD0_CONFIG
#define ACTIVE R_PC87307_LD0_ACTIVATE_ACTIVE_MASK
#define LEVEL  R_PC87307_LD0_IRQ_TYPE_LEVEL_MASK
#define POLARITY R_PC87307_LD0_IRQ_TYPE_POLARITY_MASK

#define PM_BASE   PC87307_PM_BASE
#define GPIO_BASE PC87307_GPIO_BASE

static char *tmp_dir;
static char *log_path;
static unsigned serial;

static QTestState *start(const char *args)
{
    g_free(log_path);
    log_path = g_strdup_printf("%s/log-%u", tmp_dir, serial++);
    return qtest_initf("-machine x-pc87307-test -d unimp,guest_errors "
                       "-D %s %s", log_path, args);
}

static void cfg_write(QTestState *qts, uint8_t index, uint8_t val)
{
    qtest_outb(qts, CFG_INDEX, index);
    qtest_outb(qts, CFG_DATA, val);
}

static uint8_t cfg_read(QTestState *qts, uint8_t index)
{
    qtest_outb(qts, CFG_INDEX, index);
    return qtest_inb(qts, CFG_DATA);
}

static void ld_write(QTestState *qts, int ld, uint8_t index, uint8_t val)
{
    cfg_write(qts, A_PC87307_LDN, ld);
    cfg_write(qts, index, val);
}

static uint8_t ld_read(QTestState *qts, int ld, uint8_t index)
{
    cfg_write(qts, A_PC87307_LDN, ld);
    return cfg_read(qts, index);
}

static void ld_base(QTestState *qts, int ld, uint16_t base)
{
    ld_write(qts, ld, R_B0H, base >> 8);
    ld_write(qts, ld, R_B0L, base & 0xff);
}

static void pm_write(QTestState *qts, uint8_t index, uint8_t val)
{
    qtest_outb(qts, PM_BASE + A_PC87307_PM_INDEX, index);
    qtest_outb(qts, PM_BASE + A_PC87307_PM_DATA, val);
}

static uint8_t pm_read(QTestState *qts, uint8_t index)
{
    qtest_outb(qts, PM_BASE + A_PC87307_PM_INDEX, index);
    return qtest_inb(qts, PM_BASE + A_PC87307_PM_DATA);
}

/* Linux's sequence for the board: GPIO at 0xfc0, power management at 0xfc8. */
static void enable_gpio(QTestState *qts)
{
    ld_base(qts, PM, PM_BASE);
    ld_write(qts, PM, R_ACT, ACTIVE);
    ld_base(qts, GPIO, GPIO_BASE);
    ld_write(qts, GPIO, R_ACT, ACTIVE);
    pm_write(qts, A_PC87307_FER2,
             pm_read(qts, A_PC87307_FER2) | R_PC87307_FER2_GPIO_MASK);
}

static unsigned log_count(void)
{
    g_autofree char *contents = NULL;
    unsigned n = 0;

    if (g_file_get_contents(log_path, &contents, NULL, NULL)) {
        for (const char *p = contents; (p = strstr(p, "pc87307:")); p++) {
            n++;
        }
    }
    return n;
}

static void reset_state(void)
{
    QTestState *qts = start("");

    g_assert_cmphex(cfg_read(qts, A_PC87307_SID), ==, 0xc0);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SIOC1), ==, 0x06);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SIOC2), ==, 0x03);
    g_assert_cmphex(cfg_read(qts, A_PC87307_LDN), ==, 0);
    /* Base, interrupt select, type, DMA 0 and the index 0xf0 register. */
    static const struct {
        int ld;
        uint16_t base;
        uint8_t irq, type, dma, f0;
    } reset[] = {
        { KBC, 0x0060, 1, 0x02, 4, 0x40 }, { MOUSE, 0, 12, 0x02, 4, 0 },
        { RTC, 0x0070, 8, 0x00, 4, 0 }, { FDC, 0x03f2, 6, 0x03, 2, 0x20 },
        { PARALLEL, 0x0278, 7, 0x00, 4, 0xf2 },
        { UART2, 0x02f8, 3, 0x03, 4, 0x02 },
        { UART1, 0x03f8, 4, 0x03, 4, 0x02 },
        { GPIO, 0, 0, 0, 4, 0 }, { PM, 0, 0, 0, 4, 0 },
    };
    for (int i = 0; i < ARRAY_SIZE(reset); i++) {
        int ld = reset[i].ld;
        uint16_t base = ld_read(qts, ld, R_B0H) << 8 | ld_read(qts, ld, R_B0L);

        g_assert_cmphex(base, ==, reset[i].base);
        g_assert_cmphex(ld_read(qts, ld, R_ACT), ==, ld == RTC);
        if (ld != GPIO && ld != PM && ld != MOUSE) {
            g_assert_cmphex(ld_read(qts, ld, R_IRQ), ==, reset[i].irq);
            g_assert_cmphex(ld_read(qts, ld, R_TYPE), ==, reset[i].type);
        }
        g_assert_cmphex(ld_read(qts, ld, R_DMA0), ==, reset[i].dma);
        if (reset[i].f0) {
            g_assert_cmphex(ld_read(qts, ld, R_F0), ==, reset[i].f0);
        }
    }
    g_assert_cmphex(ld_read(qts, KBC, R_B1L), ==, 0x64);
    /* Nothing decodes until a device is activated. */
    g_assert_cmphex(qtest_inb(qts, 0x3fd), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, 0x2fd), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, PM_BASE + A_PC87307_PM_DATA), ==, UNCLAIMED);
    qtest_quit(qts);
}

static void config_protocol(void)
{
    QTestState *qts = start("");

    qtest_outb(qts, CFG_INDEX, 0x5a);
    g_assert_cmphex(qtest_inb(qts, CFG_INDEX), ==, 0x5a);
    cfg_write(qts, A_PC87307_LDN, UART1);
    g_assert_cmphex(cfg_read(qts, A_PC87307_LDN), ==, UART1);
    /* A 16-bit access is an index byte then a data byte. */
    qtest_outw(qts, CFG_INDEX, UART2 << 8 | A_PC87307_LDN);
    g_assert_cmphex(cfg_read(qts, A_PC87307_LDN), ==, UART2);
    g_assert_cmphex(qtest_inw(qts, CFG_INDEX), ==, UART2 << 8 | A_PC87307_LDN);

    /* Read-only bits keep their reset value. */
    cfg_write(qts, A_PC87307_SID, 0x00);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SID), ==, 0xc0);
    ld_write(qts, UART1, R_B0L, 0xff);
    g_assert_cmphex(ld_read(qts, UART1, R_B0L), ==, 0xf8);
    ld_write(qts, KBC, R_B0L, 0x00);
    ld_write(qts, KBC, R_B1L, 0x00);
    g_assert_cmphex(ld_read(qts, KBC, R_B0L), ==, 0x00);
    g_assert_cmphex(ld_read(qts, KBC, R_B1L), ==, 0x04);
    ld_write(qts, PARALLEL, R_B0H, 0xff);
    ld_write(qts, PARALLEL, R_B0L, 0xff);
    g_assert_cmphex(ld_read(qts, PARALLEL, R_B0H), ==, 0x03);
    g_assert_cmphex(ld_read(qts, PARALLEL, R_B0L), ==, 0xfc);
    ld_write(qts, UART1, R_TYPE, 0x00);
    g_assert_cmphex(ld_read(qts, UART1, R_TYPE), ==, 0x01);
    ld_write(qts, UART1, R_DMA0, 0x00);
    g_assert_cmphex(ld_read(qts, UART1, R_DMA0), ==, 0x04);
    ld_write(qts, UART1, R_IRQ, 0xff);
    g_assert_cmphex(ld_read(qts, UART1, R_IRQ), ==, 0x0f);

    /* The lock bit freezes the scratch bits, and only reset clears it. */
    cfg_write(qts, A_PC87307_SIOC1, 0xc6);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SIOC1), ==, 0xc6);
    cfg_write(qts, A_PC87307_SIOC1, 0xe6);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SIOC1), ==, 0xe6);
    cfg_write(qts, A_PC87307_SIOC1, 0x06);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SIOC1), ==, 0xe6);
    qtest_quit(qts);
}

static void soft_reset(void)
{
    QTestState *qts = start("");

    ld_write(qts, UART1, R_IRQ, 5);
    ld_write(qts, UART1, R_ACT, ACTIVE);
    ld_write(qts, UART1, R_F0, 0x82);
    cfg_write(qts, A_PC87307_SIOC1, 0x07);
    cfg_write(qts, A_PC87307_CFG_CONTROL, R_PC87307_CFG_CONTROL_RESET_MASK);
    g_assert_cmphex(ld_read(qts, UART1, R_IRQ), ==, 4);
    g_assert_cmphex(ld_read(qts, UART1, R_ACT), ==, 0);
    /* The soft reset leaves the device registers at index 0xf0. */
    g_assert_cmphex(ld_read(qts, UART1, R_F0), ==, 0x82);
    g_assert_cmphex(cfg_read(qts, A_PC87307_SIOC1), ==, 0x07);
    qtest_quit(qts);
}

static void uart_relocation(void)
{
    QTestState *qts = start("");

    ld_write(qts, UART1, R_ACT, ACTIVE);
    /* Line status: transmitter empty. */
    g_assert_cmphex(qtest_inb(qts, 0x3fd), ==, 0x60);
    ld_base(qts, UART1, 0x03e8);
    g_assert_cmphex(qtest_inb(qts, 0x3fd), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, 0x3ed), ==, 0x60);
    /* The scratch register shows the window moved whole. */
    qtest_outb(qts, 0x3ef, 0x5a);
    g_assert_cmphex(qtest_inb(qts, 0x3ef), ==, 0x5a);
    /* The low three bits of the base are ignored. */
    ld_write(qts, UART1, R_B0L, 0xef);
    g_assert_cmphex(qtest_inb(qts, 0x3ef), ==, 0x5a);
    ld_write(qts, UART1, R_ACT, 0);
    g_assert_cmphex(qtest_inb(qts, 0x3ed), ==, UNCLAIMED);
    ld_write(qts, UART1, R_ACT, ACTIVE);
    g_assert_cmphex(qtest_inb(qts, 0x3ef), ==, 0x5a);
    qtest_quit(qts);
}

static void uart_transmit(void)
{
    g_autofree char *out = g_strdup_printf("%s/uart1", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-chardev file,id=u1,path=%s -global pc87307.uart1-chardev=u1", out);
    QTestState *qts = start(args);
    g_autofree char *contents = NULL;

    ld_write(qts, UART1, R_ACT, ACTIVE);
    qtest_outb(qts, 0x3f8, 'A');
    for (int i = 0; i < 100; i++) {
        g_free(contents);
        contents = NULL;
        if (g_file_get_contents(out, &contents, NULL, NULL) && *contents) {
            break;
        }
        g_usleep(100000);
    }
    g_assert_cmpstr(contents, ==, "A");
    qtest_quit(qts);
    unlink(out);
}

static void function_enable(void)
{
    QTestState *qts = start("");

    ld_base(qts, PM, PM_BASE);
    ld_write(qts, PM, R_ACT, ACTIVE);
    g_assert_cmphex(pm_read(qts, A_PC87307_FER1), ==, 0xff);
    g_assert_cmphex(pm_read(qts, A_PC87307_FER2), ==, 0xff);
    ld_write(qts, UART1, R_ACT, ACTIVE);
    ld_write(qts, UART2, R_ACT, ACTIVE);
    g_assert_cmphex(qtest_inb(qts, 0x3fd), ==, 0x60);
    g_assert_cmphex(qtest_inb(qts, 0x2fd), ==, 0x60);
    /* FER1 bit 6 is UART 1 and bit 5 is UART 2. The Activate bit stays. */
    pm_write(qts, A_PC87307_FER1, 0xff & ~R_PC87307_FER1_UART1_MASK);
    g_assert_cmphex(qtest_inb(qts, 0x3fd), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, 0x2fd), ==, 0x60);
    g_assert_cmphex(ld_read(qts, UART1, R_ACT), ==, 1);
    pm_write(qts, A_PC87307_FER1, 0xff);
    g_assert_cmphex(qtest_inb(qts, 0x3fd), ==, 0x60);
    pm_write(qts, A_PC87307_FER1, 0xff & ~R_PC87307_FER1_UART2_MASK);
    g_assert_cmphex(qtest_inb(qts, 0x2fd), ==, UNCLAIMED);
    qtest_quit(qts);
}

static void floppy_and_parallel(void)
{
    QTestState *qts = start("");

    /* Main status register: ready for a command (0x80) once active. */
    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, UNCLAIMED);
    ld_write(qts, FDC, R_ACT, ACTIVE);
    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, 0x80);
    ld_base(qts, FDC, 0x0370);
    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, 0x374), ==, 0x80);
    ld_write(qts, FDC, R_ACT, 0);
    g_assert_cmphex(qtest_inb(qts, 0x374), ==, UNCLAIMED);

    /* The parallel control register: reads back what was written. */
    g_assert_cmphex(qtest_inb(qts, 0x27a), ==, UNCLAIMED);
    ld_write(qts, PARALLEL, R_ACT, ACTIVE);
    qtest_outb(qts, 0x27a, 0x0c);
    g_assert_cmphex(qtest_inb(qts, 0x27a) & 0x0f, ==, 0x0c);
    ld_base(qts, PARALLEL, 0x0378);
    g_assert_cmphex(qtest_inb(qts, 0x27a), ==, UNCLAIMED);
    qtest_outb(qts, 0x37a, 0x04);
    g_assert_cmphex(qtest_inb(qts, 0x37a) & 0x0f, ==, 0x04);
    qtest_quit(qts);
}

static void irq_lines(void)
{
    QTestState *qts = start("");

    qtest_irq_intercept_out(qts, SIO);
    ld_write(qts, UART1, R_ACT, ACTIVE);
    ld_write(qts, UART2, R_ACT, ACTIVE);
    g_assert_false(qtest_get_irq(qts, 4));

    /* UART 1 on IRQ 4, high polarity: the line follows the interrupt. */
    qtest_outb(qts, 0x3f9, 0x02);
    g_assert_true(qtest_get_irq(qts, 4));
    qtest_outb(qts, 0x3f9, 0x00);
    g_assert_false(qtest_get_irq(qts, 4));

    /* Low polarity inverts it: idle is high. */
    ld_write(qts, UART1, R_TYPE, LEVEL);
    g_assert_true(qtest_get_irq(qts, 4));
    qtest_outb(qts, 0x3f9, 0x02);
    g_assert_false(qtest_get_irq(qts, 4));
    ld_write(qts, UART1, R_TYPE, LEVEL | POLARITY);
    g_assert_true(qtest_get_irq(qts, 4));

    /* Remapping moves the line. */
    ld_write(qts, UART1, R_IRQ, 9);
    g_assert_false(qtest_get_irq(qts, 4));
    g_assert_true(qtest_get_irq(qts, 9));
    /* No device on a line that is not one of the thirteen. */
    ld_write(qts, UART1, R_IRQ, 13);
    g_assert_false(qtest_get_irq(qts, 13));
    g_assert_false(qtest_get_irq(qts, 9));
    ld_write(qts, UART1, R_IRQ, 0);
    g_assert_false(qtest_get_irq(qts, 0));

    /* Two UARTs share a line: it stays up until both are quiet. */
    ld_write(qts, UART1, R_IRQ, 5);
    ld_write(qts, UART2, R_IRQ, 5);
    qtest_outb(qts, 0x2f9, 0x02);
    g_assert_true(qtest_get_irq(qts, 5));
    qtest_outb(qts, 0x3f9, 0x00);
    g_assert_true(qtest_get_irq(qts, 5));
    qtest_outb(qts, 0x2f9, 0x00);
    g_assert_false(qtest_get_irq(qts, 5));

    /* An inactive device drives nothing. */
    qtest_outb(qts, 0x3f9, 0x02);
    g_assert_true(qtest_get_irq(qts, 5));
    ld_write(qts, UART1, R_ACT, 0);
    g_assert_false(qtest_get_irq(qts, 5));
    ld_write(qts, UART1, R_ACT, ACTIVE);
    g_assert_true(qtest_get_irq(qts, 5));
    qtest_quit(qts);
}

/* The parallel port's interrupt follows its own level, whatever the type. */
static void parallel_irq(void)
{
    QTestState *qts = start("");

    qtest_irq_intercept_out(qts, SIO);
    ld_write(qts, PARALLEL, R_ACT, ACTIVE);
    g_assert_false(qtest_get_irq(qts, 7));
    qtest_outb(qts, 0x27a, 0x1c);
    qtest_outb(qts, 0x27a, 0x1c);
    g_assert_true(qtest_get_irq(qts, 7));
    ld_write(qts, PARALLEL, R_TYPE, POLARITY);
    g_assert_true(qtest_get_irq(qts, 7));
    ld_write(qts, PARALLEL, R_TYPE, 0x00);
    qtest_inb(qts, 0x279);
    g_assert_false(qtest_get_irq(qts, 7));
    qtest_quit(qts);
}

static void floppy_irq(void)
{
    QTestState *qts = start("");

    qtest_irq_intercept_out(qts, SIO);
    ld_write(qts, FDC, R_ACT, ACTIVE);
    g_assert_false(qtest_get_irq(qts, 6));
    /* Leaving reset raises the floppy controller's interrupt. */
    qtest_outb(qts, 0x3f2, 0x00);
    g_assert_false(qtest_get_irq(qts, 6));
    qtest_outb(qts, 0x3f2, 0x0c);
    g_assert_true(qtest_get_irq(qts, 6));
    qtest_quit(qts);
}

#define SRA_INTPEND 0x80
#define FLOPPY_1440K (1440 * 1024)

/* Send a command to the controller's data register. */
static void fdc_cmd(QTestState *qts, const uint8_t *cmd, int n)
{
    for (int i = 0; i < n; i++) {
        qtest_outb(qts, 0x3f5, cmd[i]);
    }
}

/* SRA bit 7 is the controller's interrupt; READ ID raises it at 20 ms. */
static void floppy_sra(void)
{
    g_autofree char *img = g_strdup_printf("%s/floppy.img", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        "-drive if=floppy,file=%s,format=raw", img);
    static const uint8_t sense[] = { 0x08 }, readid[] = { 0x4a, 0x00 };
    QTestState *qts;
    int fd = g_open(img, O_CREAT | O_WRONLY, 0600);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, FLOPPY_1440K), ==, 0);
    close(fd);
    qts = start(args);
    /* Unclaimed until the function is active, as the rest of its window. */
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, UNCLAIMED);
    ld_write(qts, FDC, R_ACT, ACTIVE);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, 0);
    /* Leaving reset raises the interrupt; SENSE INTERRUPT drops it. */
    qtest_outb(qts, 0x3f2, 0x00);
    qtest_outb(qts, 0x3f2, 0x1c);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, SRA_INTPEND);
    fdc_cmd(qts, sense, 1);
    qtest_inb(qts, 0x3f5);
    qtest_inb(qts, 0x3f5);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, 0);

    /* READ ID: no interrupt, and no result, until the controller's 20 ms. */
    fdc_cmd(qts, readid, 2);
    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, 0x10);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, 0);
    qtest_clock_step(qts, 19 * 1000 * 1000);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, 0);
    qtest_clock_step(qts, 1 * 1000 * 1000);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, SRA_INTPEND);
    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, 0xd0);
    /* ST0 to ST2, cylinder, head, record (the controller's choice), size. */
    for (int i = 0; i < 7; i++) {
        uint8_t got = qtest_inb(qts, 0x3f5);

        if (i != 5) {
            g_assert_cmphex(got, ==, i == 6 ? 0x02 : 0x00);
        }
    }
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, 0);
    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, 0x80);
    /* Switches off and on with the function. */
    ld_write(qts, FDC, R_ACT, 0);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, UNCLAIMED);
    ld_write(qts, FDC, R_ACT, ACTIVE);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, 0);
    /* Moves with the base, and a write has no effect. */
    ld_base(qts, FDC, 0x0370);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, UNCLAIMED);
    qtest_outb(qts, 0x370, 0xff);
    g_assert_cmphex(qtest_inb(qts, 0x370), ==, 0);
    qtest_quit(qts);
    unlink(img);
}

/* Without the Super I/O the ISA controller's window stops at offset 1. */
static void pc_sra_unclaimed(void)
{
    QTestState *qts = qtest_init("-machine pc");

    g_assert_cmphex(qtest_inb(qts, 0x3f4), ==, 0x80);
    g_assert_cmphex(qtest_inb(qts, 0x3f0), ==, UNCLAIMED);
    qtest_quit(qts);
}

static void gpio(void)
{
    QTestState *qts = start("-global pc87307.gpio-value=0x11");

    enable_gpio(qts);
    /* The pins read as inputs: the board revision byte. */
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x11);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P1_DIR), ==, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P1_OTYPE), ==, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P1_PULLUP), ==, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P2_DATA), ==, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P2_PULLUP), ==, 0xff);
    /* Writing an input only sets the latch. */
    qtest_outb(qts, GPIO_BASE, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x11);
    /* An output reads its latch; the other pins still read the board. */
    qtest_outb(qts, GPIO_BASE + A_PC87307_P1_DIR, 0x01);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x10);
    qtest_outb(qts, GPIO_BASE + A_PC87307_P1_DIR, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x11);
    /* The unused eight pins of port 2 read as pulled up. */
    qtest_outb(qts, GPIO_BASE + A_PC87307_P2_DATA, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P2_DATA), ==, 0xff);
    qtest_outb(qts, GPIO_BASE + A_PC87307_P2_DIR, 0x80);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P2_DATA), ==, 0x7f);

    /* Bank 1 holds the lock register, which only a reset clears. */
    cfg_write(qts, A_PC87307_SIOC2, R_PC87307_SIOC2_GPIO_BANK_MASK | 0x03);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x00);
    qtest_outb(qts, GPIO_BASE, 0xc0);
    qtest_outb(qts, GPIO_BASE, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0xc0);
    cfg_write(qts, A_PC87307_SIOC2, 0x03);
    qtest_outb(qts, GPIO_BASE + A_PC87307_P1_DIR, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P1_DIR), ==, 0x3f);
    qtest_outb(qts, GPIO_BASE + A_PC87307_P1_PULLUP, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P1_PULLUP), ==, 0xc0);
    qtest_outb(qts, GPIO_BASE + A_PC87307_P2_DIR, 0x00);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE + A_PC87307_P2_DIR), ==, 0x00);
    qtest_quit(qts);
}

static void power_management(void)
{
    QTestState *qts = start("-global pc87307.gpio-value=0x11");

    enable_gpio(qts);
    g_assert_cmphex(pm_read(qts, A_PC87307_FER1), ==, 0xff);
    g_assert_cmphex(pm_read(qts, A_PC87307_FER2), ==, 0xff);
    g_assert_cmphex(pm_read(qts, A_PC87307_PMC1), ==, 0x00);
    g_assert_cmphex(pm_read(qts, A_PC87307_PMC2), ==, 0x87);
    g_assert_cmphex(pm_read(qts, A_PC87307_PMC3), ==, 0x0e);
    g_assert_cmphex(pm_read(qts, A_PC87307_WDTO), ==, 0x00);
    g_assert_cmphex(pm_read(qts, A_PC87307_WDCF), ==, 0x00);
    g_assert_cmphex(pm_read(qts, A_PC87307_WDST), ==, 0x01);
    /* The index register keeps three bits, and the status is read only. */
    qtest_outb(qts, PM_BASE + A_PC87307_PM_INDEX, 0xff);
    g_assert_cmphex(qtest_inb(qts, PM_BASE + A_PC87307_PM_INDEX), ==, 0x07);
    pm_write(qts, A_PC87307_WDST, 0x00);
    g_assert_cmphex(pm_read(qts, A_PC87307_WDST), ==, 0x01);
    pm_write(qts, A_PC87307_PMC3, 0xff);
    g_assert_cmphex(pm_read(qts, A_PC87307_PMC3), ==, 0x0e);

    /* FER2 bit 7 gates the GPIO window. */
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x11);
    pm_write(qts, A_PC87307_FER2, 0xff & ~R_PC87307_FER2_GPIO_MASK);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, UNCLAIMED);
    pm_write(qts, A_PC87307_FER2, 0xff);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, 0x11);

    /* The base is relocatable and ignores bit 0. */
    ld_base(qts, GPIO, 0x0ff1);
    g_assert_cmphex(qtest_inb(qts, GPIO_BASE), ==, UNCLAIMED);
    g_assert_cmphex(qtest_inb(qts, 0x0ff0), ==, 0x11);
    ld_base(qts, PM, 0x0ff9);
    g_assert_cmphex(qtest_inb(qts, PM_BASE + A_PC87307_PM_DATA), ==, UNCLAIMED);
    qtest_outb(qts, 0x0ff8, 2);
    g_assert_cmphex(qtest_inb(qts, 0x0ff9), ==, 0x00);
    ld_write(qts, PM, R_ACT, 0);
    g_assert_cmphex(qtest_inb(qts, 0x0ff9), ==, UNCLAIMED);
    qtest_quit(qts);
}

static void cmos_write(QTestState *qts, uint16_t base, uint8_t index,
                       uint8_t val)
{
    qtest_outb(qts, base, index);
    qtest_outb(qts, base + 1, val);
}

static uint8_t cmos_read(QTestState *qts, uint16_t base, uint8_t index)
{
    qtest_outb(qts, base, index);
    return qtest_inb(qts, base + 1);
}

static uint8_t cmos_pattern(unsigned index)
{
    return 0x80 + index * 3;
}

/* The clock device's bank 0 is 128 bytes of RAM behind an index and data. */
static void clock_ram(void)
{
    QTestState *qts = start("");

    /* The PROM uses the RAM before it activates the device. */
    for (unsigned i = 0; i < 0x80; i++) {
        g_assert_cmphex(cmos_read(qts, 0x70, i), ==, 0);
        cmos_write(qts, 0x70, i, cmos_pattern(i));
    }
    for (unsigned i = 0; i < 0x80; i++) {
        g_assert_cmphex(cmos_read(qts, 0x70, i), ==, cmos_pattern(i));
    }
    /* The index port reads back (datasheet p. 49). */
    qtest_outb(qts, 0x70, 0x2e);
    g_assert_cmphex(qtest_inb(qts, 0x70), ==, 0x2e);
    /* Approximation pin: bit 7 of the index is dropped. */
    g_assert_cmphex(cmos_read(qts, 0x70, 0x80 | 0x2e), ==, cmos_pattern(0x2e));
    g_assert_cmphex(qtest_inb(qts, 0x70), ==, 0x2e);

    /* A reset keeps the RAM, and the device wakes up active. */
    ld_write(qts, RTC, R_ACT, 0);
    g_assert_cmphex(qtest_inb(qts, 0x71), ==, UNCLAIMED);
    qtest_system_reset(qts);
    g_assert_cmphex(cmos_read(qts, 0x70, 0x2f), ==, cmos_pattern(0x2f));

    /* The window follows the base register, the activate bit and FER1. */
    ld_base(qts, RTC, 0x0200);
    g_assert_cmphex(qtest_inb(qts, 0x71), ==, UNCLAIMED);
    g_assert_cmphex(cmos_read(qts, 0x200, 0x31), ==, cmos_pattern(0x31));
    ld_write(qts, RTC, R_ACT, 0);
    g_assert_cmphex(qtest_inb(qts, 0x201), ==, UNCLAIMED);
    ld_write(qts, RTC, R_ACT, ACTIVE);
    g_assert_cmphex(cmos_read(qts, 0x200, 0x31), ==, cmos_pattern(0x31));
    enable_gpio(qts);
    pm_write(qts, A_PC87307_FER1,
             pm_read(qts, A_PC87307_FER1) & ~R_PC87307_FER1_RTC_MASK);
    g_assert_cmphex(qtest_inb(qts, 0x201), ==, UNCLAIMED);
    qtest_quit(qts);
}

static void unmodelled_logged(void)
{
    QTestState *qts = start("");
    unsigned before = log_count();

    cfg_write(qts, A_PC87307_PNP_WAKE, 1);
    g_assert_cmpuint(log_count(), ==, before + 1);
    cfg_write(qts, 0x25, 1);
    g_assert_cmpuint(log_count(), ==, before + 2);
    ld_write(qts, 9, R_ACT, ACTIVE);
    g_assert_cmpuint(log_count(), ==, before + 3);
    /* A device with no interrupt has no interrupt select register. */
    ld_write(qts, GPIO, R_IRQ, 4);
    g_assert_cmpuint(log_count(), ==, before + 4);
    ld_write(qts, UART1, R_F0, 0x82);
    g_assert_cmpuint(log_count(), ==, before + 5);
    qtest_quit(qts);
}

static void migration(void)
{
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", tmp_dir);
    const char *args = "-global pc87307.gpio-value=0x11";
    QTestState *from = start(args);
    QTestState *to = start("-incoming defer -global pc87307.gpio-value=0x11");

    qtest_irq_intercept_out(from, SIO);
    qtest_irq_intercept_out(to, SIO);
    enable_gpio(from);
    ld_base(from, UART1, 0x03e8);
    ld_write(from, UART1, R_IRQ, 5);
    ld_write(from, UART1, R_ACT, ACTIVE);
    qtest_outb(from, 0x3ef, 0x5a);
    qtest_outb(from, 0x3e9, 0x02);
    qtest_outb(from, GPIO_BASE + A_PC87307_P1_DIR, 0x01);
    qtest_outb(from, GPIO_BASE, 0x00);
    cmos_write(from, 0x70, 0x2e, 0xa5);
    cmos_write(from, 0x70, 0x3f, 0x5c);
    qtest_outb(from, 0x70, 0x2e);
    cfg_write(from, A_PC87307_LDN, FDC);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);

    g_assert_cmphex(cfg_read(to, A_PC87307_LDN), ==, FDC);
    g_assert_cmphex(ld_read(to, UART1, R_IRQ), ==, 5);
    g_assert_cmphex(ld_read(to, UART1, R_B0L), ==, 0xe8);
    g_assert_cmphex(qtest_inb(to, 0x3ef), ==, 0x5a);
    g_assert_cmphex(qtest_inb(to, 0x3fd), ==, UNCLAIMED);
    g_assert_true(qtest_get_irq(to, 5));
    g_assert_cmphex(qtest_inb(to, GPIO_BASE), ==, 0x10);
    g_assert_cmphex(pm_read(to, A_PC87307_FER2), ==, 0xff);
    g_assert_cmphex(qtest_inb(to, 0x71), ==, 0xa5);
    g_assert_cmphex(cmos_read(to, 0x70, 0x3f), ==, 0x5c);
    qtest_outb(to, 0x3e9, 0x00);
    g_assert_false(qtest_get_irq(to, 5));
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("pc87307-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/pc87307/reset-state", reset_state);
    qtest_add_func("/pc87307/config-protocol", config_protocol);
    qtest_add_func("/pc87307/soft-reset", soft_reset);
    qtest_add_func("/pc87307/uart/relocation", uart_relocation);
    qtest_add_func("/pc87307/uart/transmit", uart_transmit);
    qtest_add_func("/pc87307/function-enable", function_enable);
    qtest_add_func("/pc87307/floppy-and-parallel", floppy_and_parallel);
    qtest_add_func("/pc87307/irq/lines", irq_lines);
    qtest_add_func("/pc87307/irq/floppy", floppy_irq);
    qtest_add_func("/pc87307/floppy-sra", floppy_sra);
    qtest_add_func("/pc87307/pc-sra-unclaimed", pc_sra_unclaimed);
    qtest_add_func("/pc87307/parallel-irq", parallel_irq);
    qtest_add_func("/pc87307/gpio", gpio);
    qtest_add_func("/pc87307/power-management", power_management);
    qtest_add_func("/pc87307/clock-ram", clock_ram);
    qtest_add_func("/pc87307/unmodelled-logged", unmodelled_logged);
    qtest_add_func("/pc87307/migration", migration);
    ret = g_test_run();
    for (unsigned i = 0; i < serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/log-%u", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
