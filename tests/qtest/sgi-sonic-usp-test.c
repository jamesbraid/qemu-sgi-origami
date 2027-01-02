/*
 * Register-contract tests for the Sonic Solutions USP audio board on a
 * Bridge test head.
 *
 * Expected values are restated from the manual page, sonic-usp.rst, not
 * shared with the device. The page rates most of them a software
 * expectation or an approximation; the tests keep the model and the page
 * in step and prove nothing about the board.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "libqos/libqos-malloc.h"
#include "libqos/pci.h"
#include "libqos/pci-sgi-bridge.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"
#include "hw/pci/pci_regs.h"
#include "sgi-migrate.h"

#define SLOT            1

/* The 1 MiB window, in base address register 1. */
#define WINDOW_BAR      1
#define WINDOW_SIZE     (1 * MiB)

#define CSR             0x80000
#define CSR_FRAME0      (CSR + 0x00)
#define CSR_FRAME1      (CSR + 0x04)
#define CSR_INT_STATUS  (CSR + 0x08)
#define CSR_EEPROM      (CSR + 0x40)
#define CSR_CLOCK       (CSR + 0x48)
#define CSR_SCSI_GLUE   (CSR + 0x4c)
#define CSR_SCSI_STATUS (CSR + 0x50)
#define CSR_MISC        (CSR + 0x54)
#define CSR_RESET       (CSR + 0x7c)

#define DSP_PORT(n)     (0xa0000 + 0x20 * (n))
#define DSP_ICR         0x00
#define DSP_CVR         0x04
#define DSP_ISR         0x08
#define DSP_IVR         0x0c
#define DSP_TXH         0x14
#define DSP_TXM         0x18
#define DSP_TXL         0x1c

#define ISR_RXDF        0x01
#define ISR_TXDE        0x02
#define ISR_TRDY        0x04
#define ISR_HF2         0x08
#define ISR_HF3         0x10
#define ICR_RREQ        0x01
#define ICR_TREQ        0x02
#define ICR_HF0         0x08
#define ICR_HF1         0x10
#define ICR_INIT        0x80
#define CVR_HC          0x80
#define SCSI_REG(n)     (0xa0080 + 4 * (n))
#define EPROM(n)        (0xe0000 + 4 * (n))

typedef struct Board {
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev;
    QPCIBar bar;
    uint64_t barsize;
    char *log;
    bool threaded;              /* it runs in the host's time */
} Board;

static QGuestAllocator alloc;

/* SONIC_USP_ENGINE=jit runs every board on the JIT; unset, the default. */
static bool engine_is_jit(void)
{
    return !g_strcmp0(getenv("SONIC_USP_ENGINE"), "jit");
}

static Board board_start(const char *extra, bool logging)
{
    Board b = { 0 };

    qpci_sgi_bridge_alloc_init(&alloc, 0);
    if (logging) {
        int fd = g_file_open_tmp("sgi-sonic-usp-XXXXXX.log", &b.log, NULL);

        g_assert_cmpint(fd, >=, 0);
        close(fd);
    }
    b.qts = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                        "-device sgi-sonic-usp,id=usp,bus=pci,addr=%d%s %s%s%s",
                        SLOT, engine_is_jit() ? ",dsp-engine=jit" : "",
                        logging ? "-d unimp,guest_errors -D " : "",
                        b.log ?: "", extra);
    b.bus = qpci_init_sgi_bridge(b.qts, &alloc);
    b.threaded = strstr(extra, "dsp-thread=on");
    return b;
}

static void board_enable(Board *b)
{
    b->dev = qpci_device_find(b->bus, QPCI_DEVFN(SLOT, 0));
    g_assert_nonnull(b->dev);
    b->bar = qpci_iomap(b->dev, WINDOW_BAR, &b->barsize);
    qpci_device_enable(b->dev);
}

static void board_quit(Board *b)
{
    g_free(b->dev);
    qpci_free_sgi_bridge(b->bus);
    qtest_quit(b->qts);
    alloc_destroy(&alloc);
    if (b->log) {
        unlink(b->log);
        g_free(b->log);
    }
}

static uint32_t rd(Board *b, uint64_t off)
{
    return qpci_io_readl(b->dev, b->bar, off);
}

static void wr(Board *b, uint64_t off, uint32_t val)
{
    qpci_io_writel(b->dev, b->bar, off, val);
}

/* The EEPROM: bits of the word at CSR_EEPROM, the clock idling high. */
#define EE_DI           0x01
#define EE_DO           0x02
#define EE_CLK          0x04
#define EE_CS           0x10

static void ee_select(Board *b)
{
    wr(b, CSR_EEPROM, EE_CLK);
    wr(b, CSR_EEPROM, EE_CLK | EE_CS);
}

static void ee_deselect(Board *b)
{
    wr(b, CSR_EEPROM, EE_CLK);
}

/* Each bit goes out with the clock low and is taken on the rising edge. */
static void ee_put(Board *b, uint8_t byte)
{
    for (int i = 7; i >= 0; i--) {
        uint8_t d = EE_CS | ((byte >> i) & 1);

        wr(b, CSR_EEPROM, d);
        wr(b, CSR_EEPROM, d | EE_CLK);
    }
}

/* The part's bit is up after the falling edge and read with the clock high. */
static uint8_t ee_get(Board *b)
{
    uint8_t v = 0;

    for (int i = 0; i < 8; i++) {
        wr(b, CSR_EEPROM, EE_CS);
        wr(b, CSR_EEPROM, EE_CS | EE_CLK);
        v = v << 1 | !!(rd(b, CSR_EEPROM) & EE_DO);
    }
    return v;
}

static uint8_t ee_read(Board *b, unsigned int addr)
{
    ee_put(b, 0xc9);
    ee_put(b, addr >> 8);
    ee_put(b, addr & 0xff);
    return ee_get(b);
}

static void ee_write(Board *b, unsigned int addr, uint8_t val)
{
    ee_put(b, 0xc1);
    ee_put(b, addr >> 8);
    ee_put(b, addr & 0xff);
    ee_put(b, val);
}

#define S_TCL           0x0
#define S_TCM           0x1
#define S_FIFO          0x2
#define S_CMD           0x3
#define S_STAT          0x4             /* write: destination bus ID */
#define S_INTR          0x5             /* write: select timeout */
#define S_SEQ           0x6
#define S_FLAGS         0x7
#define S_CFG1          0x8
#define S_CCF           0x9
#define S_CFG2          0xb
#define S_CFG3          0xc
#define S_TCH           0xe

#define S_CMD_FLUSH     0x01
#define S_CMD_RESET     0x02
#define S_CMD_BUSRESET  0x03
#define S_CMD_TI        0x10
#define S_CMD_DMA       0x80
#define S_CMD_MSGACC    0x12
#define S_CMD_SEL       0x41
#define S_CMD_SELATN    0x42
#define S_CMD_ENSEL     0x44
#define S_CMD_DISSEL    0x45
#define S_CFG1_NOREPORT 0x40
#define S_INTR_FC       0x08
#define S_INTR_BS       0x10
#define S_INTR_DC       0x20
#define S_INTR_RST      0x80

static uint32_t sr(Board *b, unsigned int n)
{
    return rd(b, SCSI_REG(n));
}

static void sw(Board *b, unsigned int n, uint32_t val)
{
    wr(b, SCSI_REG(n), val);
}

/* Whether the emulator's log has said @needle. */
static bool logged(Board *b, const char *needle)
{
    g_autofree char *text = NULL;

    g_assert_true(g_file_get_contents(b->log, &text, NULL, NULL));
    return strstr(text, needle) != NULL;
}

static unsigned int logged_count(Board *b, const char *needle)
{
    g_autofree char *text = NULL;
    unsigned int n = 0;

    g_assert_true(g_file_get_contents(b->log, &text, NULL, NULL));
    for (char *p = strstr(text, needle); p; p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

/*
 * Identity: the vendor and device the driver registers for. The class,
 * subsystem and revision are the model's choice (the page rates them
 * *approximation*), the interrupt pin follows interrupt line A.
 */
static void test_identity(void)
{
    Board b = board_start("", false);

    b.dev = qpci_device_find(b.bus, QPCI_DEVFN(SLOT, 0));
    g_assert_nonnull(b.dev);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_VENDOR_ID), ==, 0x1263);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_DEVICE_ID), ==, 0x00c9);
    g_assert_cmphex(qpci_config_readl(b.dev, PCI_CLASS_REVISION), ==,
                    0x04800000);
    g_assert_cmphex(qpci_config_readb(b.dev, PCI_HEADER_TYPE), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_VENDOR_ID), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_ID), ==, 0);
    g_assert_cmphex(qpci_config_readb(b.dev, PCI_INTERRUPT_PIN), ==, 1);
    /* Only function 0 answers. */
    g_assert_null(qpci_device_find(b.bus, QPCI_DEVFN(SLOT, 1)));
    board_quit(&b);
}

/*
 * Base address registers: space 9, the driver's window, is BAR1 and 1 MiB.
 * BAR0 is the model's choice: not implemented, so it sizes to zero.
 */
static void test_bars(void)
{
    Board b = board_start("", false);
    uint32_t value;

    b.dev = qpci_device_find(b.bus, QPCI_DEVFN(SLOT, 0));
    qpci_config_writel(b.dev, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(b.dev, PCI_BASE_ADDRESS_0), ==, 0);
    qpci_config_writel(b.dev, PCI_BASE_ADDRESS_1, 0xffffffff);
    value = qpci_config_readl(b.dev, PCI_BASE_ADDRESS_1);
    /* 32-bit memory, not prefetchable, 1 MiB. */
    g_assert_cmphex(value & 0xf, ==, 0);
    g_assert_cmphex(value & ~0xfu, ==, (uint32_t)-WINDOW_SIZE);
    for (unsigned int i = 2; i < 6; i++) {
        qpci_config_writel(b.dev, PCI_BASE_ADDRESS_0 + 4 * i, 0xffffffff);
        g_assert_cmphex(qpci_config_readl(b.dev, PCI_BASE_ADDRESS_0 + 4 * i),
                        ==, 0);
    }
    board_quit(&b);
}

/*
 * Each control block register holds one byte in bits 7:0 and the bytes do
 * not alias. Bits 31:8 read zero, and a write to them is dropped.
 */
static void test_control_block(void)
{
    static const uint32_t regs[] = {
        CSR_FRAME0, CSR_FRAME1, CSR_CLOCK, CSR_SCSI_GLUE, CSR_MISC,
        CSR_RESET,
    };
    Board b = board_start("", true);

    board_enable(&b);
    g_assert_cmpuint(b.barsize, ==, WINDOW_SIZE);
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        g_assert_cmphex(rd(&b, regs[i]), ==, 0);
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        wr(&b, regs[i], (uint32_t)(0x10 + 0x11 * i));
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        g_assert_cmphex(rd(&b, regs[i]), ==, (uint32_t)(0x10 + 0x11 * i));
    }
    /* The driver's interrupt handler stores 32 bits of zero. */
    wr(&b, CSR_MISC, 0);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0);
    g_assert_cmphex(rd(&b, CSR_CLOCK), ==, 0x32);
    /* The bits above the register's byte are dropped. */
    wr(&b, CSR_MISC, 0xffffff01);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0x01);
    g_assert_true(logged(&b, "bits 31:8 of a control block register"));
    /*
     * The driver's interrupt handler stores the library's raw byte, so it
     * lands in lane 3 and the register byte, lane 0, is written 0.
     */
    wr(&b, CSR_MISC, 0x01000000);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0);
    board_quit(&b);
}

/*
 * Interrupt status reads zero, since no source exists to set the SCSI bit,
 * and is read only. The SCSI status and the offsets
 * between registers are not modelled: they read zero and keep nothing, and
 * leave a log line, except a read of the SCSI status, which the library
 * makes after every SCSI write.
 */
static void test_control_block_unmodelled(void)
{
    static const uint32_t regs[] = {
        CSR_INT_STATUS, CSR_SCSI_STATUS, CSR + 0x0c, CSR + 0x44,
        CSR + 0x78,
    };
    Board b = board_start("", true);

    board_enable(&b);
    for (unsigned int i = 0; i < G_N_ELEMENTS(regs); i++) {
        wr(&b, regs[i], 0xff);
        g_assert_cmphex(rd(&b, regs[i]), ==, 0);
    }
    g_assert_true(logged(&b, "write to the read-only interrupt status"));
    g_assert_true(logged(&b, "write of unmodelled control block register, "
                         "window offset 0x80050"));
    g_assert_false(logged(&b, "read of unmodelled control block register, "
                          "window offset 0x80050"));
    board_quit(&b);
}

/*
 * The EEPROM answers its serial protocol: a status poll reads 0xa0 and the
 * commands 0x84 and 0x86 are taken; a read returns the library's header, the
 * revision and the serial number from the property, big-endian; a write
 * sticks, also across a deselect; an unknown command is logged; and the word
 * is not an unmodelled register.
 */
static void test_eeprom(void)
{
    Board b = board_start(" -global sgi-sonic-usp.eeprom-serial=4321", true);
    uint32_t serial = 0;

    board_enable(&b);
    ee_select(&b);
    ee_put(&b, 0xc8);
    g_assert_cmphex(ee_get(&b), ==, 0xa0);
    ee_put(&b, 0x84);
    ee_put(&b, 0x86);
    ee_put(&b, 0xc8);
    g_assert_cmphex(ee_get(&b), ==, 0xa0);
    ee_deselect(&b);

    ee_select(&b);
    for (unsigned int i = 0; i < 4; i++) {
        g_assert_cmphex(ee_read(&b, 0x1cc + i), ==, "HDLA"[i]);
        serial = serial << 8 | ee_read(&b, 0x1fc + i);
    }
    g_assert_cmpuint(serial, ==, 4321);
    g_assert_cmphex(ee_read(&b, 0x1d0), ==, 'A');
    g_assert_cmphex(ee_read(&b, 0x1d1), ==, 3);
    g_assert_cmphex(ee_read(&b, 0x1f8), ==, 0xff);
    g_assert_cmphex(ee_read(&b, 0x10), ==, 0xff);
    ee_write(&b, 0x10, 0x5a);
    ee_put(&b, 0xc8);
    g_assert_cmphex(ee_get(&b), ==, 0xa0);
    ee_deselect(&b);
    ee_select(&b);
    g_assert_cmphex(ee_read(&b, 0x10), ==, 0x5a);
    g_assert_false(logged(&b, "EEPROM command"));
    ee_put(&b, 0x55);
    g_assert_true(logged(&b, "EEPROM command 0x55"));
    ee_deselect(&b);
    g_assert_false(logged(&b, "unmodelled"));
    board_quit(&b);
}

/*
 * A reset write with bit 0 resets the DSPs and bit 2 the SCSI controller, and
 * says nothing. Bit 1 is stored and does nothing, also without a log line.
 */
static void test_reset_control(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    wr(&b, CSR_RESET, 0x01);
    wr(&b, CSR_RESET, 0);
    wr(&b, CSR_RESET, 0x04);
    wr(&b, CSR_RESET, 0x02);
    g_assert_cmphex(rd(&b, CSR_RESET), ==, 0x02);
    wr(&b, CSR_RESET, 0x07);
    g_assert_cmphex(rd(&b, CSR_RESET), ==, 0x07);
    g_assert_false(logged(&b, "unmodelled"));
    board_quit(&b);
}

/*
 * The EPROM window, the SCSI controller registers the page does not name and
 * the regions it leaves unknown are not modelled. A read returns zero and a
 * write keeps nothing.
 */
static void test_unmodelled_window(void)
{
    static const uint32_t unknown[] = {
        0x00000, 0x20000, 0x40000, 0x60000, 0xc0000, 0x80080, 0xa00c0,
        0xffffc,
    };
    Board b = board_start("", true);

    board_enable(&b);
    for (unsigned int n = 0xa; n < 0x10; n++) {
        if (n == 0xa || n == 0xd || n == 0xf) {
            wr(&b, SCSI_REG(n), 0x55);
            g_assert_cmphex(rd(&b, SCSI_REG(n)), ==, 0);
        }
    }
    wr(&b, EPROM(0), 0xaa);
    g_assert_cmphex(rd(&b, EPROM(0)), ==, 0);
    g_assert_cmphex(rd(&b, EPROM(0x1000)), ==, 0);
    for (unsigned int i = 0; i < G_N_ELEMENTS(unknown); i++) {
        wr(&b, unknown[i], 0x77);
        g_assert_cmphex(rd(&b, unknown[i]), ==, 0);
    }
    g_assert_true(logged(&b, "write of unmodelled SCSI controller register, "
                         "window offset 0xa00a8"));
    g_assert_true(logged(&b, "read of unmodelled SCSI controller register, "
                         "window offset 0xa00bc"));
    g_assert_true(logged(&b, "read of unmodelled EPROM window, window "
                         "offset 0xe0000"));
    g_assert_true(logged(&b, "read of unmodelled window region, window "
                         "offset 0x20000"));
    board_quit(&b);
}

/*
 * The window answers 32-bit accesses only; a narrower one is refused and
 * logged, and leaves the register alone.
 */
static void test_narrow_access(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    wr(&b, CSR_MISC, 0x01);
    qpci_io_writeb(b.dev, b.bar, CSR_MISC, 0);
    qpci_io_writeb(b.dev, b.bar, CSR_MISC + 3, 0);
    qpci_io_writew(b.dev, b.bar, CSR_MISC + 2, 0);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0x01);
    /* The Bridge reports the refused cycle; the register never saw it. */
    g_assert_true(logged(&b, "in a base address register of sgi-sonic-usp, "
                         "whose model decodes nothing there"));
    board_quit(&b);
}

/* ------------------------------------------------------------------ */
/* The DSPs                                                            */
/* ------------------------------------------------------------------ */

/*
 * DSP56001 instruction words, assembled from the user's manual, appendix A:
 * MOVEP between X:pp and X memory or an immediate, JCLR and JSET on X:pp,
 * JMP and JSR to a short address, the X: and Y: data moves with the absolute
 * and (R0) addressing modes, ANDI to MR and RTI.
 */
#define X_PCDDR         0xffe3
#define X_PCD           0xffe5
#define X_HCR           0xffe8
#define X_HSR           0xffe9
#define X_HTX           0xffeb          /* HRX when read */
#define X_PBC           0xffe0
#define X_PBDDR         0xffe2
#define X_PBD           0xffe4
#define X_TCSR          0xffde
#define X_TCR           0xffdf
#define X_CRA           0xffec
#define X_CRB           0xffed
#define X_SSISR         0xffee
#define X_SSITX         0xffef
#define X_IPR           0xffff

#define PP(a)           ((a) & 0x3f)
#define MOVEP_I(a)      (0x08f480u | PP(a))     /* MOVEP #xxxxxx,X:a */
#define MOVEP_RD(a)     (0x087080u | PP(a))     /* MOVEP X:a,X:abs */
#define MOVEP_WR(a)     (0x08f080u | PP(a))     /* MOVEP X:abs,X:a */
#define JCLR(b, a)      (0x0a8080u | (PP(a) << 8) | (b))
#define JSET(b, a)      (0x0a80a0u | (PP(a) << 8) | (b))
#define JMP(a)          (0x0c0000u | (a))
#define JEQ(a)          (0x0ea000u | (a))
#define TST_A           0x200003u
#define CLR_A           0x200013u
#define JSR(a)          (0x0d0000u | (a))
/* The register field is split around the memory space bit, 19. */
#define MOVE_SP(sp, w, d, ea) \
    (0x404000u | ((sp) << 19) | (((d) >> 3) << 20) | (((d) & 7) << 16) | \
     ((w) << 15) | ((ea) << 8))
#define MOVE_X(w, d, ea) MOVE_SP(0, w, d, ea)
#define MOVE_Y(w, d, ea) MOVE_SP(1, w, d, ea)
#define ANDI_MR(m)      (0x0000b8u | ((m) << 8))
#define NOP             0x000000u
#define MOVE_OMR_X      0x05703au               /* MOVE OMR,X:abs */
/* REP #n: the high four bits of the count go in bits 3:0. */
#define REP_I(n)        (0x0600a0u | (((n) & 0xff) << 8) | ((n) >> 8))
#define RTI             0x000004u
/* MOVEM: W loads the register from P:(R0), else stores it there. */
#define MOVEM_P(w, d)   (0x074080u | ((w) << 15) | (0x20 << 8) | (d))
#define EA_ABS          0x30
#define EA_R0           0x20
#define EA_R0_POSTINC   0x18
#define REG_R0          0x10
#define REG_A1          0x0c

#define IMAGE_WORDS     512

typedef struct Image {
    uint32_t w[IMAGE_WORDS];
    unsigned pc;
} Image;

static void put(Image *i, uint32_t w)
{
    g_assert_cmpuint(i->pc, <, IMAGE_WORDS);
    i->w[i->pc++] = w;
}

/* Wait for HSR bit @b to read 1. */
static void put_wait(Image *i, unsigned b)
{
    put(i, JCLR(b, X_HSR));
    put(i, i->pc - 1);
}

/* A program that sends 0xc0ffee, then echoes every word the host sends. */
static void image_echo(Image *i)
{
    unsigned loop;

    put(i, MOVEP_I(X_HTX));
    put(i, 0xc0ffee);
    loop = i->pc;
    put_wait(i, 0);
    put(i, MOVEP_RD(X_HTX));
    put(i, 0x20);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, JMP(loop));
}

/*
 * A monitor that serves the host commands 0x13 to 0x16 as X and Y memory
 * writes and reads: the host queues an address, then for a write a word. It
 * stands in for the monitor in the page, whose image is not used here.
 */
static unsigned handler(Image *i, bool y, bool write)
{
    unsigned entry = i->pc;

    /* MOVE_X(1, ...) loads a register; MOVE_X(0, ...) stores it. */
    put_wait(i, 0);
    put(i, MOVE_X(1, REG_R0, EA_ABS));
    put(i, X_HTX);
    if (write) {
        put_wait(i, 0);
        put(i, MOVE_X(1, REG_A1, EA_ABS));
        put(i, X_HTX);
        put(i, y ? MOVE_Y(0, REG_A1, EA_R0) : MOVE_X(0, REG_A1, EA_R0));
    } else {
        put(i, NOP);
        put(i, y ? MOVE_Y(1, REG_A1, EA_R0) : MOVE_X(1, REG_A1, EA_R0));
        put_wait(i, 1);
        put(i, MOVE_X(0, REG_A1, EA_ABS));
        put(i, X_HTX);
    }
    put(i, RTI);
    return entry;
}

#define CMD_WX          0x13
#define CMD_WY          0x14
#define CMD_RX          0x15
#define CMD_RY          0x16
#define CMD_WP          0x17
#define CMD_RP          0x18

/* Like handler(), for P memory through MOVEM P:(R0),A1 and its store. */
static unsigned handler_p(Image *i, bool write)
{
    unsigned entry = i->pc;

    put_wait(i, 0);
    put(i, MOVE_X(1, REG_R0, EA_ABS));
    put(i, X_HTX);
    if (write) {
        put_wait(i, 0);
        put(i, MOVE_X(1, REG_A1, EA_ABS));
        put(i, X_HTX);
        put(i, MOVEM_P(0, REG_A1));
    } else {
        put(i, NOP);
        put(i, MOVEM_P(1, REG_A1));
        put_wait(i, 1);
        put(i, MOVE_X(0, REG_A1, EA_ABS));
        put(i, X_HTX);
    }
    put(i, RTI);
    return entry;
}

static void image_monitor(Image *i)
{
    unsigned main_pc = 0x40, h[6];

    i->pc = 0x50;
    h[0] = handler(i, false, true);
    h[1] = handler(i, true, true);
    h[2] = handler(i, false, false);
    h[3] = handler(i, true, false);
    h[4] = handler_p(i, true);
    h[5] = handler_p(i, false);
    i->pc = 0;
    put(i, JMP(main_pc));
    for (unsigned int n = 0; n < 6; n++) {
        i->pc = 2 * (CMD_WX + n);
        put(i, JSR(h[n]));
    }
    i->pc = main_pc;
    put(i, MOVEP_I(X_IPR));
    put(i, 0x400);              /* host interrupts at level 0 */
    put(i, MOVEP_I(X_HCR));
    put(i, 0x04);               /* host command interrupt on */
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

static unsigned int isr(Board *b, unsigned int n)
{
    return rd(b, DSP_PORT(n) + DSP_ISR);
}

static void settle(Board *b)
{
    qtest_clock_step(b->qts, 500 * 1000);
}

static bool wait_isr(Board *b, unsigned int n, unsigned int mask,
                     unsigned int want)
{
    for (unsigned int i = 0; i < (b->threaded ? 5000 : 400); i++) {
        if ((isr(b, n) & mask) == want) {
            return true;
        }
        if (i >= 400) {
            g_usleep(1000);     /* a busy host may be slow to run a thread */
        }
        qtest_clock_step(b->qts, 50 * 1000);
    }
    return false;
}

static void reset_dsps(Board *b)
{
    wr(b, CSR_RESET, 0x01);
    wr(b, CSR_RESET, 0);
}

static void put_word(Board *b, unsigned int n, uint32_t w)
{
    wr(b, DSP_PORT(n) + DSP_TXH, (w >> 16 & 0xff));
    wr(b, DSP_PORT(n) + DSP_TXM, (w >> 8 & 0xff));
    wr(b, DSP_PORT(n) + DSP_TXL, (w & 0xff));
}

static uint32_t get_word(Board *b, unsigned int n)
{
    uint32_t w = rd(b, DSP_PORT(n) + DSP_TXH) << 16;

    w |= rd(b, DSP_PORT(n) + DSP_TXM) << 8;
    return w | rd(b, DSP_PORT(n) + DSP_TXL);
}

/* The library's load: HF1, 512 words each sent after ISR reads 0x06, ICR 0. */
static void dsp_load(Board *b, unsigned int n, const Image *img)
{
    wr(b, DSP_PORT(n) + DSP_ICR, ICR_HF1);
    for (unsigned int i = 0; i < IMAGE_WORDS; i++) {
        g_assert_cmphex(isr(b, n), ==, ISR_TXDE | ISR_TRDY);
        put_word(b, n, img->w[i]);
    }
    settle(b);
    wr(b, DSP_PORT(n) + DSP_ICR, 0);
}

static void send_word(Board *b, unsigned int n, uint32_t w)
{
    g_assert_true(wait_isr(b, n, ISR_TRDY, ISR_TRDY));
    put_word(b, n, w);
}

static void mon_write(Board *b, unsigned int n, bool y, uint32_t addr,
                      uint32_t val)
{
    wr(b, DSP_PORT(n) + DSP_CVR, (CVR_HC | (y ? CMD_WY : CMD_WX)));
    send_word(b, n, addr);
    send_word(b, n, val);
    g_assert_true(wait_isr(b, n, ISR_TRDY, ISR_TRDY));
    settle(b);
}

static void mon_write_p(Board *b, unsigned int n, uint32_t addr, uint32_t val)
{
    wr(b, DSP_PORT(n) + DSP_CVR, CVR_HC | CMD_WP);
    send_word(b, n, addr);
    send_word(b, n, val);
    g_assert_true(wait_isr(b, n, ISR_TRDY, ISR_TRDY));
    settle(b);
}

static uint32_t mon_read_p(Board *b, unsigned int n, uint32_t addr)
{
    wr(b, DSP_PORT(n) + DSP_CVR, CVR_HC | CMD_RP);
    send_word(b, n, addr);
    g_assert_true(wait_isr(b, n, ISR_RXDF, ISR_RXDF));
    return get_word(b, n);
}

static uint32_t mon_read(Board *b, unsigned int n, bool y, uint32_t addr)
{
    wr(b, DSP_PORT(n) + DSP_CVR, (CVR_HC | (y ? CMD_RY : CMD_RX)));
    send_word(b, n, addr);
    g_assert_true(wait_isr(b, n, ISR_RXDF, ISR_RXDF));
    return get_word(b, n);
}

static void dsp_load_monitor(Board *b, unsigned int n)
{
    Image img = { 0 };

    image_monitor(&img);
    dsp_load(b, n, &img);
}

/* A system reset clears the control block. */
static void test_reset(void)
{
    Board b = board_start("", false);
    uint32_t base;

    board_enable(&b);
    wr(&b, CSR_MISC, 0x01);
    wr(&b, CSR_CLOCK, 0x42);
    base = qpci_config_readl(b.dev, PCI_BASE_ADDRESS_1);
    qtest_system_reset(b.qts);
    /* Reset also clears the decode: put the window back before reading. */
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_COMMAND), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_VENDOR_ID), ==, 0);
    g_assert_cmphex(qpci_config_readw(b.dev, PCI_SUBSYSTEM_ID), ==, 0);
    qpci_config_writel(b.dev, PCI_BASE_ADDRESS_1, base);
    qpci_device_enable(b.dev);
    g_assert_cmphex(rd(&b, CSR_MISC), ==, 0);
    g_assert_cmphex(rd(&b, CSR_CLOCK), ==, 0);
    board_quit(&b);
}

/*
 * The control block, a DSP's program and host port, DSP 2's serial port and
 * timer, and the level of port B pin 14 cross a migration.
 */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sonic-usp-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Board from = board_start("", false), to = { 0 };
    Image echo = { 0 };
    g_autofree char *incoming = g_strdup_printf("-incoming %s", uri);

    board_enable(&from);
    wr(&from, CSR_MISC, 0x01);
    wr(&from, CSR_FRAME1, 0x5a);
    /* Shared RAM and dynamic RAM cells, and a row latch, written by DSP 0. */
    reset_dsps(&from);
    dsp_load_monitor(&from, 0);
    settle(&from);
    mon_write(&from, 0, true, 0xf010, 0x424242);
    mon_write(&from, 0, false, 0xd000 + 9, 0);
    mon_write(&from, 0, true, 0xe000 + 3, 0x353535);
    mon_write(&from, 0, false, 0x4800, 0x484848);
    /* An EEPROM cell, written and the part deselected. */
    ee_select(&from);
    ee_write(&from, 0x20, 0x42);
    ee_deselect(&from);
    /* Controller state: configuration 3 and two bytes in the FIFO. */
    sw(&from, S_CFG3, 3);
    sw(&from, S_FIFO, 0x5a);
    sw(&from, S_FIFO, 0xa5);
    /* DSP 2's serial port and timer, and pin 14 driven low by its latch. */
    dsp_load_monitor(&from, 2);
    dsp_load_monitor(&from, 3);
    settle(&from);
    mon_write(&from, 2, false, X_CRA, 0x4001);
    mon_write(&from, 2, false, X_CRB, 0x0800);
    mon_write(&from, 2, false, X_TCSR, 0x01);
    mon_write(&from, 2, false, X_PBDDR, 0x4000);
    g_assert_cmphex(mon_read(&from, 3, false, X_PBD) & 0x4000, ==, 0);
    /* A DSP with a program running, and a word it has sent and been read. */
    image_echo(&echo);
    dsp_load(&from, 1, &echo);
    g_assert_true(wait_isr(&from, 1, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&from, 1), ==, 0xc0ffee);

    to.qts = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-sonic-usp,id=usp,bus=pci,addr=%d %s",
                         SLOT, incoming);
    qtest_qmp_assert_success(from.qts, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    sgi_migrate_resume(to.qts);
    to.dev = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 0));
    g_assert_nonnull(to.dev);
    to.bar = from.bar;                  /* the config space says where */

    g_assert_cmphex(qpci_config_readw(to.dev, PCI_DEVICE_ID), ==, 0x00c9);
    g_assert_cmphex(rd(&to, CSR_MISC), ==, 0x01);
    g_assert_cmphex(rd(&to, CSR_FRAME1), ==, 0x5a);
    g_assert_cmphex(rd(&to, CSR_FRAME0), ==, 0);
    g_assert_cmpuint(sr(&to, S_CFG3), ==, 3);
    g_assert_cmpuint(sr(&to, S_FLAGS) & 0x1f, ==, 2);
    g_assert_cmphex(sr(&to, S_FIFO), ==, 0x5a);
    ee_select(&to);
    g_assert_cmphex(ee_read(&to, 0x20), ==, 0x42);
    g_assert_cmphex(ee_read(&to, 0x1d1), ==, 3);
    ee_deselect(&to);
    g_assert_cmphex(mon_read(&to, 0, false, 0xf010), ==, 0x424242);
    g_assert_cmphex(mon_read(&to, 0, true, 0xe000 + 3), ==, 0x353535);
    g_assert_cmphex(mon_read(&to, 0, true, 0x4800), ==, 0x484848);
    g_assert_cmphex(mon_read(&to, 2, false, X_CRA), ==, 0x4001);
    g_assert_cmphex(mon_read(&to, 2, false, X_CRB), ==, 0x0800);
    g_assert_cmphex(mon_read(&to, 2, false, X_TCSR) & 0x01, ==, 0x01);
    g_assert_cmphex(mon_read(&to, 3, false, X_PBD) & 0x4000, ==, 0);
    /* The program survived and still answers. */
    put_word(&to, 1, 0x123456);
    g_assert_true(wait_isr(&to, 1, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&to, 1), ==, 0x123456);

    g_free(from.dev);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.dev);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    g_rmdir(dir);
}

/*
 * After a reset pulse each DSP's four host port registers read ICR 0x00, CVR
 * 0x12, ISR 0x06 and IVR 0x0f, and a write to one DSP's port leaves the
 * others alone.
 */
static void test_dsp_reset_values(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    reset_dsps(&b);
    for (unsigned int n = 0; n < 4; n++) {
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_ICR), ==, 0x00);
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_CVR), ==, 0x12);
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_ISR), ==, 0x06);
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_IVR), ==, 0x0f);
        /* The slot between IVR and the data bytes reads zero. */
        g_assert_cmphex(rd(&b, DSP_PORT(n) + 0x10), ==, 0);
    }
    wr(&b, DSP_PORT(1) + DSP_ICR, ICR_HF1);
    wr(&b, DSP_PORT(1) + DSP_IVR, 0x55);
    g_assert_cmphex(rd(&b, DSP_PORT(1) + DSP_ICR), ==, 0x10);
    g_assert_cmphex(rd(&b, DSP_PORT(1) + DSP_IVR), ==, 0x55);
    for (unsigned int n = 0; n < 4; n += 2) {
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_ICR), ==, 0);
        g_assert_cmphex(rd(&b, DSP_PORT(n) + DSP_IVR), ==, 0x0f);
    }
    /* A reset pulse puts them all back. */
    reset_dsps(&b);
    g_assert_cmphex(rd(&b, DSP_PORT(1) + DSP_ICR), ==, 0);
    g_assert_cmphex(rd(&b, DSP_PORT(1) + DSP_IVR), ==, 0x0f);
    board_quit(&b);
}

/* The first diagnostic phase wants 0 from the operating mode register. */
static void test_dsp_operating_mode(void)
{
    Board b = board_start("", false);
    Image i = { 0 };

    put(&i, MOVE_OMR_X);
    put(&i, X_HTX);
    put(&i, JMP(i.pc));
    board_enable(&b);
    reset_dsps(&b);
    for (unsigned int n = 0; n < 4; n++) {
        dsp_load(&b, n, &i);
        g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, n), ==, 0);
    }
    board_quit(&b);
}

/*
 * The library's bootstrap: ICR 0x10, 512 words each sent after ISR reads
 * 0x06, ICR 0. The loaded program sends a word, then echoes what it is sent.
 */
static void test_bootstrap_runs_program(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_echo(&img);
    dsp_load(&b, 2, &img);
    /* The program has put its word in HTX; the host side sees it. */
    g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 2), ==, 0xc0ffee);
    g_assert_cmphex(isr(&b, 2) & ISR_RXDF, ==, 0);
    put_word(&b, 2, 0x123456);
    g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 2), ==, 0x123456);
    /* The other DSPs still wait for a bootstrap: nothing was sent. */
    g_assert_cmphex(isr(&b, 0), ==, 0x06);
    g_assert_cmphex(isr(&b, 3), ==, 0x06);
    board_quit(&b);
}

/*
 * Setting HF0 in ICR ends the bootstrap before 512 words and starts the
 * program at P:0.
 */
static void test_bootstrap_early_end(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_echo(&img);
    for (unsigned int i = 0; i < 9; i++) {
        put_word(&b, 0, img.w[i]);
    }
    settle(&b);
    g_assert_cmphex(isr(&b, 0) & ISR_RXDF, ==, 0);
    wr(&b, DSP_PORT(0) + DSP_ICR, ICR_HF0);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, 0xc0ffee);
    board_quit(&b);
}

/* A poll brings the board to the present, with its timer standing still. */
static void test_host_poll(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_echo(&img);
    dsp_load(&b, 0, &img);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, 0xc0ffee);
    qtest_clock_timers(b.qts, false);
    put_word(&b, 0, 0x123456);
    qtest_clock_step(b.qts, 10 * 1000);
    g_assert_cmphex(isr(&b, 0) & ISR_RXDF, ==, ISR_RXDF);
    g_assert_cmphex(get_word(&b, 0), ==, 0x123456);
    qtest_clock_timers(b.qts, true);
    board_quit(&b);
}

/*
 * A host command raises the exception at twice its vector, the DSP clears
 * CVR bit 7 when it takes it, and the host queues words the handler reads.
 * The monitor writes and reads X and Y at 0x3010, which fold to different
 * cells of the external RAM.
 */
static void check_host_command(Board *b, unsigned int n)
{
    wr(b, DSP_PORT(n) + DSP_CVR, (CVR_HC | CMD_WX));
    send_word(b, n, 0x3010);
    send_word(b, n, 0x112233);
    g_assert_true(wait_isr(b, n, ISR_TRDY, ISR_TRDY));
    settle(b);
    g_assert_cmphex(rd(b, DSP_PORT(n) + DSP_CVR), ==, (uint32_t)CMD_WX);
}

/*
 * A word and then a command. The command's interrupt ranks above the word's,
 * but is a bus write later, so a DSP that takes both finds the word stored.
 */
static void check_command_after_word(const char *args, unsigned int rounds)
{
    Board b = board_start(args, false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    put(&img, JMP(0x40));
    img.pc = 0x20;
    put(&img, MOVEP_RD(X_HTX));         /* the word, to X:0x20 */
    put(&img, 0x20);
    img.pc = 0x24;
    put(&img, MOVEP_WR(X_HTX));         /* command 0x12 sends it back */
    put(&img, 0x20);
    img.pc = 0x40;
    put(&img, MOVEP_I(X_IPR));
    put(&img, 0x0400);
    put(&img, MOVEP_I(X_HCR));
    put(&img, 0x05);                    /* HRIE and HCIE */
    put(&img, ANDI_MR(0xfc));
    put(&img, JMP(img.pc));
    for (unsigned int n = 0; n < 4; n++) {
        dsp_load(&b, n, &img);
    }
    settle(&b);
    for (unsigned int i = 1; i <= rounds; i++) {
        if (i % 50 == 0) {      /* the DSPs stand still, and go on */
            qtest_qmp_assert_success(b.qts, "{ 'execute': 'stop' }");
            qtest_qmp_assert_success(b.qts, "{ 'execute': 'cont' }");
        }
        for (unsigned int n = 0; n < 4; n++) {
            put_word(&b, n, i << 8 | n);
            wr(&b, DSP_PORT(n) + DSP_CVR, CVR_HC | 0x12);
        }
        for (unsigned int n = 0; n < 4; n++) {
            g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
            g_assert_cmphex(get_word(&b, n), ==, i << 8 | n);
        }
    }
    board_quit(&b);
}

static void test_command_after_word(void)
{
    check_command_after_word("", 60);
}

static void test_monitor(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 1);
    settle(&b);
    check_host_command(&b, 1);
    g_assert_cmphex(mon_read(&b, 1, false, 0x3010), ==, 0x112233);
    g_assert_cmphex(mon_read(&b, 1, true, 0x3010), ==, 0);
    mon_write(&b, 1, true, 0x3010, 0xabcdef);
    g_assert_cmphex(mon_read(&b, 1, true, 0x3010), ==, 0xabcdef);
    g_assert_cmphex(mon_read(&b, 1, false, 0x3010), ==, 0x112233);
    /* The on-chip X and Y RAM are separate. */
    mon_write(&b, 1, false, 0x0010, 0x654321);
    g_assert_cmphex(mon_read(&b, 1, false, 0x0010), ==, 0x654321);
    g_assert_cmphex(mon_read(&b, 1, true, 0x0010), ==, 0);
    /* The DSPs do not share it. */
    dsp_load_monitor(&b, 2);
    settle(&b);
    g_assert_cmphex(mon_read(&b, 2, false, 0x3010), ==, 0);
    board_quit(&b);
}

/*
 * One RAM seen alike in X and Y at 0x4000-0xbfff; X folds up by 0x8000 and
 * Y by 0x4000 below it, so they stay apart at 0x3000.
 */
static void test_dsp_external_ram(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 1);
    settle(&b);
    for (unsigned int k = 0; k < 8; k++) {
        mon_write(&b, 1, false, 0x4800 + k * 0x1000, k * 0x010101);
    }
    for (unsigned int j = 0; j < 4; j++) {
        g_assert_cmphex(mon_read(&b, 1, false, 0x0800 + j * 0x1000), ==,
                        (4 + j) * 0x010101);
        g_assert_cmphex(mon_read(&b, 1, true, 0x0800 + j * 0x1000), ==,
                        j * 0x010101);
    }
    for (unsigned int k = 0; k < 8; k++) {
        g_assert_cmphex(mon_read(&b, 1, false, 0x4800 + k * 0x1000), ==,
                        k * 0x010101);
        g_assert_cmphex(mon_read(&b, 1, true, 0x4800 + k * 0x1000), ==,
                        k * 0x010101);
    }
    /* A write in one space shows in the other where they are one RAM. */
    mon_write(&b, 1, true, 0x6123, 0xabcdef);
    g_assert_cmphex(mon_read(&b, 1, false, 0x6123), ==, 0xabcdef);
    /* Below 0x4000 a write lands in the folded cell and nowhere else. */
    mon_write(&b, 1, false, 0x1234, 0x111111);
    mon_write(&b, 1, true, 0x1234, 0x222222);
    g_assert_cmphex(mon_read(&b, 1, false, 0x1234), ==, 0x111111);
    g_assert_cmphex(mon_read(&b, 1, true, 0x1234), ==, 0x222222);
    g_assert_cmphex(mon_read(&b, 1, false, 0x9234), ==, 0x111111);
    g_assert_cmphex(mon_read(&b, 1, true, 0x5234), ==, 0x222222);
    /* Its edges: the first and last word, and the gaps either side. */
    mon_write(&b, 1, false, 0x4000, 0x010203);
    mon_write(&b, 1, true, 0xbfff, 0x040506);
    g_assert_cmphex(mon_read(&b, 1, true, 0x4000), ==, 0x010203);
    g_assert_cmphex(mon_read(&b, 1, false, 0xbfff), ==, 0x040506);
    g_assert_cmphex(mon_read(&b, 1, false, 0xc000), ==, 0);
    g_assert_true(logged(&b, "DSP 1: read of unmodelled X:0xc000"));
    mon_write(&b, 1, false, 0x3fff, 0x070809);
    mon_write(&b, 1, true, 0x3fff, 0x0a0b0c);
    g_assert_cmphex(mon_read(&b, 1, false, 0xbfff), ==, 0x070809);
    g_assert_cmphex(mon_read(&b, 1, true, 0x7fff), ==, 0x0a0b0c);
    g_assert_cmphex(mon_read(&b, 1, false, 0x07ff), ==, 0);
    g_assert_true(logged(&b, "DSP 1: read of unmodelled X:0x07ff"));
    /* The diagnostic program's look-ahead reads are quiet, in X alone. */
    g_assert_cmphex(mon_read(&b, 1, false, 0x0100), ==, 0);
    g_assert_cmphex(mon_read(&b, 1, true, 0x0100), ==, 0);
    g_assert_true(logged(&b, "DSP 1: read of unmodelled Y:0x0100"));
    g_assert_false(logged(&b, "unmodelled X:0x0100"));
    /* The RAM is each DSP's own. */
    dsp_load_monitor(&b, 2);
    settle(&b);
    g_assert_cmphex(mon_read(&b, 2, false, 0x6123), ==, 0);
    board_quit(&b);
}

/*
 * The address bus is 16 bits: the monitor loads the address word whole into
 * a 24-bit register, and the bits above 16 must not hide the on-chip RAM.
 */
static void test_dsp_address_bus(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 1);
    settle(&b);
    mon_write(&b, 1, false, 0x100018, 0x5a5a5a);
    g_assert_cmphex(mon_read(&b, 1, false, 0x0018), ==, 0x5a5a5a);
    mon_write(&b, 1, true, 0x500014, 0xa5a5a5);
    g_assert_cmphex(mon_read(&b, 1, true, 0x400014), ==, 0xa5a5a5);
    g_assert_cmphex(mon_read(&b, 1, true, 0x0014), ==, 0xa5a5a5);
    g_assert_cmphex(mon_read(&b, 1, false, 0x0014), ==, 0);
    g_assert_false(logged(&b, "unmodelled X:0x0018"));
    g_assert_false(logged(&b, "unmodelled Y:0x0014"));
    board_quit(&b);
}

/* External program RAM is each DSP's own, from P:0x0200 to 0xffff. */
static void test_dsp_external_pram(void)
{
    static const uint32_t addrs[] = { 0x0200, 0x3040, 0x3371, 0x3fff, 0x4000,
                                      0x4800, 0xbecb, 0xffff };
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    dsp_load_monitor(&b, 1);
    settle(&b);
    for (unsigned int k = 0; k < G_N_ELEMENTS(addrs); k++) {
        mon_write_p(&b, 0, addrs[k], 0x010101 * (k + 1));
    }
    for (unsigned int k = 0; k < G_N_ELEMENTS(addrs); k++) {
        g_assert_cmphex(mon_read_p(&b, 0, addrs[k]), ==, 0x010101 * (k + 1));
    }
    /* Not the other DSP's. */
    g_assert_cmphex(mon_read_p(&b, 1, 0x4800), ==, 0);
    g_assert_false(logged(&b, "unmodelled P:"));
    board_quit(&b);
}

/*
 * P shows the data RAM's words at 0x4000 to 0xbfff: the programs run code the
 * host writes as data, and read words of their own code through Y to patch it.
 */
static void test_dsp_shared_spaces(void)
{
    static const uint32_t addrs[] = { 0x4000, 0x56ec, 0x9800, 0xb000, 0xbfff };
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    for (unsigned int n = 0; n < 4; n++) {
        dsp_load_monitor(&b, n);
    }
    settle(&b);
    for (unsigned int n = 0; n < 4; n++) {
        for (unsigned int k = 0; k < ARRAY_SIZE(addrs); k++) {
            uint32_t v = 0x100000 * (n + 1) + k;

            mon_write_p(&b, n, addrs[k], v);
            g_assert_cmphex(mon_read(&b, n, true, addrs[k]), ==, v);
            g_assert_cmphex(mon_read(&b, n, false, addrs[k]), ==, v);
            mon_write(&b, n, true, addrs[k], ~v & 0xffffff);
            g_assert_cmphex(mon_read_p(&b, n, addrs[k]), ==, ~v & 0xffffff);
        }
        /* Below it they are apart. */
        mon_write_p(&b, n, 0x3f80, 0x111111);
        g_assert_cmphex(mon_read(&b, n, true, 0x3f80), !=, 0x111111);
        g_assert_cmphex(mon_read(&b, n, false, 0x3f80), !=, 0x111111);
    }
    /* Each DSP has its own. */
    g_assert_cmphex(mon_read_p(&b, 0, 0x4000), !=, mon_read_p(&b, 3, 0x4000));
    board_quit(&b);
}

/* X:0xfffd keeps what is written and is logged once per DSP. */
static void test_dsp_pctl(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    mon_write(&b, 0, false, 0xfffd, 0x050001);
    mon_write(&b, 0, false, 0xfffd, 0x0a0002);
    g_assert_cmphex(mon_read(&b, 0, false, 0xfffd), ==, 0x0a0002);
    g_assert_cmpuint(logged_count(&b, "DSP 0: write of 0x"), ==, 1);
    board_quit(&b);
}

/* The serial communication interface keeps what is written, and is empty. */
static void test_dsp_sci(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    mon_write(&b, 0, false, 0xfff0, 0x0123);
    g_assert_cmphex(mon_read(&b, 0, false, 0xfff0), ==, 0x0123);
    mon_write(&b, 0, false, 0xfff2, 0x0045);
    g_assert_cmphex(mon_read(&b, 0, false, 0xfff1), ==, 3);     /* TDRE, TRNE */
    board_quit(&b);
}

/* An access the page does not describe is logged and reads zero. */
static void test_dsp_unknown_access(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    g_assert_cmphex(mon_read(&b, 0, false, 0x0200), ==, 0);
    mon_write(&b, 0, true, 0x0201, 0x1);
    g_assert_cmphex(mon_read(&b, 0, false, 0xffc3), ==, 0);
    g_assert_true(logged(&b, "DSP 0: read of unmodelled X:0x0200"));
    g_assert_true(logged(&b, "DSP 0: write of unmodelled Y:0x0201"));
    g_assert_true(logged(&b, "DSP 0: read of unmodelled X:0xffc3"));
    board_quit(&b);
}

/*
 * Phase 1 of the diagnostic as the host sees it: the DSP raises HF2 with a
 * word in the receive bytes, the host reads it, pulses ICR HF0 until HF2
 * falls, and clears ICR. The words are the ones the page lists, sent by a
 * program written for the test.
 */
static const uint32_t phase1_words[] = {
    0, 0xa5a5a5, 0x5a5a5a, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 2, 7,
};

static void image_phase1(Image *i)
{
    for (unsigned int n = 0; n < G_N_ELEMENTS(phase1_words); n++) {
        put(i, MOVEP_I(X_HTX));
        put(i, phase1_words[n]);
        put_wait(i, 1);                 /* HTX has reached the host */
        put(i, MOVEP_I(X_HCR));
        put(i, 0x08);                   /* raise HF2 */
        put_wait(i, 3);                 /* host HF0 up */
        put(i, MOVEP_I(X_HCR));
        put(i, 0);
        put(i, JSET(3, X_HSR));         /* host HF0 down */
        put(i, i->pc - 1);
    }
    put(i, JMP(i->pc));
}

static uint32_t phase1_handshake(Board *b, unsigned int n)
{
    uint32_t w;

    g_assert_true(wait_isr(b, n, ISR_HF2 | ISR_HF3, ISR_HF2));
    w = get_word(b, n);
    wr(b, DSP_PORT(n) + DSP_ICR, ICR_HF0);
    g_assert_true(wait_isr(b, n, ISR_HF2, 0));
    wr(b, DSP_PORT(n) + DSP_ICR, 0);
    return w;
}

static void test_phase1(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_phase1(&img);
    for (unsigned int n = 0; n < 4; n++) {
        dsp_load(&b, n, &img);
    }
    for (unsigned int n = 0; n < 4; n++) {
        for (unsigned int k = 0; k < G_N_ELEMENTS(phase1_words); k++) {
            uint32_t w = phase1_handshake(&b, n);

            /* The first word is not looked at. */
            if (k) {
                g_assert_cmphex(w, ==, phase1_words[k]);
            }
        }
        g_assert_cmphex(isr(&b, n) & (ISR_HF2 | ISR_HF3), ==, 0);
    }
    board_quit(&b);
}

/* DSP @n's dynamic RAM row latch: an X write at 0xd000 plus the row. */
static void dram_row(Board *b, unsigned int n, uint32_t row)
{
    mon_write(b, n, false, 0xd000 + row, 0);
}

static void dram_put(Board *b, unsigned int n, uint32_t col, uint32_t val)
{
    mon_write(b, n, true, 0xe000 + col, val);
}

static uint32_t dram_get(Board *b, unsigned int n, uint32_t col)
{
    return mon_read(b, n, true, 0xe000 + col);
}

static void all_monitors(Board *b)
{
    reset_dsps(b);
    for (unsigned int n = 0; n < 4; n++) {
        dsp_load_monitor(b, n);
    }
    settle(b);
}

/*
 * Memory at 0xf000 to 0xf7ff is one RAM for all four DSPs and answers in X
 * and in Y. Y:0xffc0 up shows its top 64 words to every DSP, so the barrier
 * cells at Y:0xfffc to 0xffff are shared, and so is Y:0xfff5. DSP 3 also
 * reads Y:0xf800 up as the RAM, as its diagnostic needs. Nothing else above
 * 0xf7ff is RAM.
 */
static void test_dsp_shared_ram(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    all_monitors(&b);
    for (unsigned int w = 0; w < 4; w++) {
        mon_write(&b, w, true, 0xf000, 0x89abcd + w);
        mon_write(&b, w, true, 0xf7ff, 0x765432 + w);
        for (unsigned int r = 0; r < 4; r++) {
            g_assert_cmphex(mon_read(&b, r, true, 0xf000), ==, 0x89abcd + w);
            g_assert_cmphex(mon_read(&b, r, false, 0xf7ff), ==, 0x765432 + w);
            g_assert_cmphex(mon_read(&b, r, true, 0xffff), ==, 0x765432 + w);
        }
        g_assert_cmphex(mon_read(&b, 3, true, 0xf800), ==, 0x89abcd + w);
    }
    mon_write(&b, 2, false, 0xf123, 0x13579b);
    g_assert_cmphex(mon_read(&b, 0, true, 0xf123), ==, 0x13579b);
    g_assert_cmphex(mon_read(&b, 3, true, 0xf800 + 0x123), ==, 0x13579b);
    g_assert_false(logged(&b, "unmodelled"));
    /* A write through the top alias reaches every DSP: the barrier cells. */
    mon_write(&b, 1, true, 0xfffc, 0x000001);
    g_assert_cmphex(mon_read(&b, 0, true, 0xfffc), ==, 1);
    g_assert_cmphex(mon_read(&b, 3, true, 0xf7fc), ==, 1);
    mon_write(&b, 0, true, 0xffc0, 0x00beef);
    g_assert_cmphex(mon_read(&b, 2, true, 0xf7c0), ==, 0xbeef);
    g_assert_false(logged(&b, "unmodelled"));
    /* The rest of 0xf800 up is not RAM for DSPs 0 to 2, nor in X. */
    g_assert_cmphex(mon_read(&b, 0, true, 0xf800), ==, 0);
    g_assert_true(logged(&b, "DSP 0: read of unmodelled Y:0xf800"));
    g_assert_cmphex(mon_read(&b, 3, false, 0xf800), ==, 0);
    g_assert_true(logged(&b, "DSP 3: read of unmodelled X:0xf800"));
    mon_write(&b, 3, true, 0xf800, 0x222222);
    g_assert_true(logged(&b, "DSP 3: write of unmodelled Y:0xf800"));
    g_assert_cmphex(mon_read(&b, 3, true, 0xf000), ==, 0x89abcd + 3);
    /* Y:0xfff5 is the cell at Y:0xf7f5, shared by all four DSPs. */
    mon_write(&b, 0, true, 0xf7f5, 0x111111);
    g_assert_cmphex(mon_read(&b, 3, true, 0xfff5), ==, 0x111111);
    mon_write(&b, 1, true, 0xfff5, 0x222222);
    g_assert_cmphex(mon_read(&b, 3, true, 0xf7f5), ==, 0x222222);
    /* X:0xffc0 up is not RAM. */
    g_assert_cmphex(mon_read(&b, 3, false, 0xffc0), ==, 0);
    g_assert_true(logged(&b, "DSP 3: read of unmodelled X:0xffc0"));
    board_quit(&b);
}

/* The first of rows 512, 1024 and 2048 that aliases row 0, or 0. */
static unsigned int dram_alias_row(Board *b)
{
    static const unsigned int rows[] = { 512, 1024, 2048 };

    dram_row(b, 0, 0);
    dram_put(b, 0, 0, 0xa5a5a5);
    for (unsigned int i = 0; i < G_N_ELEMENTS(rows); i++) {
        dram_row(b, 0, rows[i]);
        dram_put(b, 0, 0, 0x5a5a5a);
        dram_row(b, 0, 0);
        if (dram_get(b, 0, 0) != 0xa5a5a5) {
            return rows[i];
        }
    }
    return 0;
}

static void check_dram_size(const char *kwords, unsigned int alias_row)
{
    Board b = board_start(kwords, false);

    board_enable(&b);
    all_monitors(&b);
    g_assert_cmpuint(dram_alias_row(&b), ==, alias_row);
    board_quit(&b);
}

/*
 * Dynamic RAM as the third diagnostic phase probes it: an X write at
 * 0xd000 plus a row latches the row, Y accesses at 0xe000 plus a column
 * reach the cell, and rows repeat modulo the row count, which gives the
 * size the library records.
 */
static void test_dsp_dram_size(void)
{
    check_dram_size("", 2048);
    check_dram_size("-global sgi-sonic-usp.dram-kwords=256", 512);
    check_dram_size("-global sgi-sonic-usp.dram-kwords=1024", 1024);
    check_dram_size("-global sgi-sonic-usp.dram-kwords=4096", 2048);
    check_dram_size("-global sgi-sonic-usp.dram-kwords=16384", 0);
}

static void test_dsp_dram_access(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    all_monitors(&b);
    /* The default is 4096 K words, 2048 rows of 2048 columns. */
    dram_row(&b, 0, 5);
    dram_put(&b, 0, 7, 0xabcdef);
    dram_put(&b, 0, 8, 0x1abcdef);      /* 24 bits */
    g_assert_cmphex(dram_get(&b, 0, 7), ==, 0xabcdef);
    g_assert_cmphex(dram_get(&b, 0, 8), ==, 0xabcdef);
    g_assert_cmphex(dram_get(&b, 0, 7 + 2048), ==, 0xabcdef);
    g_assert_cmphex(dram_get(&b, 0, 9), ==, 0);
    /* The row latch is each DSP's own, the cells are shared. */
    dram_row(&b, 1, 6);
    g_assert_cmphex(dram_get(&b, 1, 7), ==, 0);
    g_assert_cmphex(dram_get(&b, 0, 7), ==, 0xabcdef);
    dram_row(&b, 1, 5 + 2048);
    g_assert_cmphex(dram_get(&b, 1, 7), ==, 0xabcdef);
    /* A DSP reset puts the row latch back at row 0. */
    dram_row(&b, 0, 0);
    dram_put(&b, 0, 7, 0x123456);
    dram_row(&b, 0, 5);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    g_assert_cmphex(dram_get(&b, 0, 7), ==, 0x123456);
    g_assert_false(logged(&b, "unmodelled"));
    /* The page's programs use both spaces at both windows. */
    mon_write(&b, 0, true, 0xd000 + 5, 0);
    g_assert_cmphex(mon_read(&b, 0, false, 0xe007), ==, 0xabcdef);
    mon_write(&b, 0, false, 0xe008, 0x777777);
    g_assert_cmphex(dram_get(&b, 0, 8), ==, 0x777777);
    g_assert_false(logged(&b, "unmodelled"));
    /* The row window is write only. */
    g_assert_cmphex(mon_read(&b, 0, false, 0xd000), ==, 0);
    g_assert_true(logged(&b, "DSP 0: read of unmodelled X:0xd000"));
    board_quit(&b);
}

/*
 * A size the library cannot record is refused at realize. A QEMU that does
 * not refuse would run for ever, so it is killed after a while.
 */
static void test_dram_property(void)
{
    g_autofree char *cmd = g_strdup_printf(
        "%s -machine none -accel qtest -qtest stdio -display none "
        QPCI_SGI_BRIDGE_HEAD
        "-device sgi-sonic-usp,bus=pci,addr=%d,dram-kwords=300",
        qtest_qemu_binary(NULL), SLOT);
    g_auto(GStrv) argv = NULL;
    g_autoptr(GString) err = g_string_new(NULL);
    GPid pid;
    int errfd, status;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL,
                                           G_SPAWN_DO_NOT_REAP_CHILD |
                                           G_SPAWN_STDIN_FROM_DEV_NULL,
                                           NULL, NULL, &pid, NULL, NULL,
                                           &errfd, NULL));
    for (;;) {
        GPollFD pfd = { .fd = errfd, .events = G_IO_IN };
        char buf[256];
        ssize_t n;

        if (g_poll(&pfd, 1, 10000) == 0) {
            kill(pid, SIGKILL);
            break;
        }
        n = read(errfd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        g_string_append_len(err, buf, n);
    }
    close(errfd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_nonnull(strstr(err->str, "dram-kwords must be 256, 1024, 4096 "
                            "or 16384"));
}

/*
 * A DSP that sets port C pin 2 as an output and high asks the board for its
 * interrupt, if the board interrupt enable (miscellaneous control bit 0) is
 * on, and drops it when the pin goes low.
 */
#define BRIDGE_INT_STATUS (0x40000000ull + 0x100 + 4)
#define PIN_INTA_BRIDGE  (1u << SLOT)

static bool bridge_pin(Board *b)
{
    return qtest_readl(b->qts, BRIDGE_INT_STATUS) & PIN_INTA_BRIDGE;
}

static void test_dsp_interrupt(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    put(&img, MOVEP_I(X_PCDDR));
    put(&img, 0x04);
    put(&img, MOVEP_I(X_PCD));
    put(&img, 0x04);
    put_wait(&img, 3);                  /* host HF0 up */
    put(&img, MOVEP_I(X_PCD));
    put(&img, 0);
    put(&img, JMP(img.pc));
    dsp_load(&b, 3, &img);
    settle(&b);
    g_assert_false(bridge_pin(&b));     /* the enable is off */
    wr(&b, CSR_MISC, 0x01);
    g_assert_true(bridge_pin(&b));
    wr(&b, CSR_MISC, 0);
    g_assert_false(bridge_pin(&b));
    wr(&b, CSR_MISC, 0x01);
    g_assert_true(bridge_pin(&b));
    wr(&b, DSP_PORT(3) + DSP_ICR, ICR_HF0);
    settle(&b);
    g_assert_false(bridge_pin(&b));
    board_quit(&b);
}

/*
 * TRDY is TXDE and an empty DSP receive register (the user's manual, printed
 * p. 10-23): a word the DSP has not read leaves TXDE set and TRDY clear.
 */
static void test_dsp_trdy(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    g_assert_cmphex(isr(&b, 0) & (ISR_TXDE | ISR_TRDY), ==,
                    ISR_TXDE | ISR_TRDY);
    put_word(&b, 0, 0x3010);
    g_assert_cmphex(isr(&b, 0) & (ISR_TXDE | ISR_TRDY), ==, ISR_TXDE);
    /* A read command takes the word as its address and answers. */
    wr(&b, DSP_PORT(0) + DSP_CVR, (CVR_HC | CMD_RX));
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    get_word(&b, 0);
    g_assert_true(wait_isr(&b, 0, ISR_TRDY, ISR_TRDY));
    board_quit(&b);
}

/*
 * INIT (ICR bit 7) executes what TREQ and RREQ select and clears itself
 * (printed pp. 10-21 and 10-37): RREQ empties the receive side, TREQ the
 * transmit side.
 */
static void test_dsp_init(void)
{
    Board b = board_start("", false);
    Image echo = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_echo(&echo);
    dsp_load(&b, 0, &echo);
    dsp_load_monitor(&b, 1);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    wr(&b, DSP_PORT(0) + DSP_ICR, (ICR_INIT | ICR_RREQ));
    g_assert_cmphex(isr(&b, 0) & ISR_RXDF, ==, 0);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_ICR), ==, ICR_RREQ);
    settle(&b);
    put_word(&b, 1, 0x3010);
    g_assert_cmphex(isr(&b, 1) & ISR_TRDY, ==, 0);
    wr(&b, DSP_PORT(1) + DSP_ICR, (ICR_INIT | ICR_TREQ));
    g_assert_cmphex(isr(&b, 1) & ISR_TRDY, ==, ISR_TRDY);
    g_assert_cmphex(rd(&b, DSP_PORT(1) + DSP_ICR), ==, ICR_TREQ);
    /* With neither request set INIT leaves the data registers alone. */
    put_word(&b, 1, 0x3010);
    wr(&b, DSP_PORT(1) + DSP_ICR, ICR_INIT);
    g_assert_cmphex(isr(&b, 1) & ISR_TRDY, ==, 0);
    g_assert_cmphex(rd(&b, DSP_PORT(1) + DSP_ICR), ==, 0);
    board_quit(&b);
}

#define PBC_WORD1       0x7a0010
#define PBC_WORD2       0x7a0011

/* Once HF0 is up: PBC := 2, report; once HF1 is up: PBC := 0, report. */
static void image_pbc(Image *i)
{
    put(i, JCLR(3, X_HSR));
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_PBC));
    put(i, 2);
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, PBC_WORD1);
    put(i, JCLR(4, X_HSR));             /* the host has read it: HF1 */
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_PBC));
    put(i, 0);
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, PBC_WORD2);
    put(i, JMP(i->pc));
}

static void test_dsp_pbc_reset(void)
{
    Board b = board_start("", true);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_pbc(&img);
    dsp_load(&b, 0, &img);
    wr(&b, DSP_PORT(0) + DSP_ICR, ICR_HF0);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, PBC_WORD1);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_ICR), ==, ICR_HF0);
    wr(&b, DSP_PORT(0) + DSP_ICR, ICR_HF0 | ICR_HF1);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, PBC_WORD2);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_ICR), ==, 0);
    board_quit(&b);
}

/* The DMA mode bits (ICR 6:5) show in ISR bit 6 and are logged. */
static void test_dsp_dma_mode(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    g_assert_cmphex(isr(&b, 2) & 0x40, ==, 0);
    wr(&b, DSP_PORT(2) + DSP_ICR, 0x20);
    g_assert_cmphex(isr(&b, 2) & 0x40, ==, 0x40);
    g_assert_true(logged(&b, "DSP 2: host interface DMA mode (ICR 0x20)"));
    wr(&b, DSP_PORT(2) + DSP_ICR, 0);
    g_assert_cmphex(isr(&b, 2) & 0x40, ==, 0);
    board_quit(&b);
}

/*
 * A program that enables one host interrupt at level 0. The receive handler
 * at P:0x20 echoes the word it reads, the transmit handler at P:0x22 sends
 * a fixed one.
 */
#define IRQ_TX_WORD     0xbeef01

static void image_host_irq(Image *i, unsigned hcr, bool rx)
{
    unsigned h = 0x50;

    i->pc = h;
    if (rx) {
        put(i, MOVEP_RD(X_HTX));
        put(i, 0x20);
        put(i, MOVEP_WR(X_HTX));
        put(i, 0x20);
    } else {
        put(i, MOVEP_I(X_HTX));
        put(i, IRQ_TX_WORD);
    }
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = rx ? 0x20 : 0x22;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, 0x400);
    put(i, MOVEP_I(X_HCR));
    put(i, hcr);
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

/* HRIE takes the host receive interrupt at P:0x20, and only when set. */
static void test_dsp_rx_interrupt(void)
{
    Board b = board_start("", false);
    Image on = { 0 }, off = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_host_irq(&on, 0x01, true);
    image_host_irq(&off, 0x00, true);
    dsp_load(&b, 0, &on);
    dsp_load(&b, 1, &off);
    settle(&b);
    put_word(&b, 0, 0x112233);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, 0x112233);
    put_word(&b, 1, 0x112233);
    settle(&b);
    g_assert_cmphex(isr(&b, 1) & ISR_RXDF, ==, 0);
    board_quit(&b);
}

/* HTIE takes the host transmit interrupt at P:0x22, and only when set. */
static void test_dsp_tx_interrupt(void)
{
    Board b = board_start("", false);
    Image on = { 0 }, off = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_host_irq(&on, 0x02, false);
    image_host_irq(&off, 0x00, false);
    dsp_load(&b, 0, &on);
    dsp_load(&b, 1, &off);
    settle(&b);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, IRQ_TX_WORD);
    settle(&b);
    g_assert_cmphex(isr(&b, 1) & ISR_RXDF, ==, 0);
    board_quit(&b);
}

/*
 * A host command and a received word pending together at one level: the
 * command goes first (DSP56000/56001 User's Manual Table 8-6, DSP56002
 * User's Manual Table 3-5). The program holds both until HCP is set; each
 * handler sends a word once the transmit register is free, so the order the
 * host reads them in is the order the handlers ran.
 */
#define ORDER_CMD_WORD  0x0c0001
#define ORDER_RX_WORD   0x112233

static void image_host_order(Image *i, unsigned int cmd_vec)
{
    i->pc = 0x50;                       /* command handler */
    put(i, JCLR(1, X_HSR));
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_HTX));
    put(i, ORDER_CMD_WORD);
    put(i, RTI);
    i->pc = 0x58;                       /* receive handler: echo the word */
    put(i, MOVEP_RD(X_HTX));
    put(i, 0x20);
    put(i, JCLR(1, X_HSR));
    put(i, i->pc - 1);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x20;
    put(i, JSR(0x58));
    i->pc = cmd_vec;
    put(i, JSR(0x50));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, 0x400);
    put(i, MOVEP_I(X_HCR));
    put(i, 0x05);                       /* HRIE and HCIE */
    put(i, JCLR(2, X_HSR));             /* wait for HCP */
    put(i, i->pc - 1);
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

static void host_priority(unsigned int hv)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_host_order(&img, hv * 2);
    dsp_load(&b, 0, &img);
    settle(&b);
    put_word(&b, 0, ORDER_RX_WORD);
    wr(&b, DSP_PORT(0) + DSP_CVR, CVR_HC | hv);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, ORDER_CMD_WORD);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, ORDER_RX_WORD);
    board_quit(&b);
}

/* The last host command vector, 0x3e, ranks with the others. */
static void test_dsp_host_priority(void)
{
    host_priority(0x1a);
    host_priority(0x1f);
}

/*
 * The serial port: a program turns the transmitter on, writes a word and
 * reads the status at once, polls for TDE, reads it again, then turns the
 * transmitter off and reads it a last time. It then sends the four status
 * words to the host.
 */
static void image_ssi_status(Image *i)
{
    i->pc = 0;
    put(i, MOVEP_I(X_CRB));
    put(i, 0x001000);                   /* TE */
    put(i, MOVEP_RD(X_SSISR));
    put(i, 0x20);
    put(i, MOVEP_I(X_SSITX));
    put(i, 0x1234);
    put(i, MOVEP_RD(X_SSISR));
    put(i, 0x21);
    put(i, JCLR(6, X_SSISR));           /* wait for TDE */
    put(i, i->pc - 1);
    put(i, MOVEP_RD(X_SSISR));
    put(i, 0x22);
    put(i, MOVEP_I(X_CRB));
    put(i, 0);
    put(i, MOVEP_RD(X_SSISR));
    put(i, 0x23);
    for (unsigned int n = 0; n < 4; n++) {
        put_wait(i, 1);
        put(i, MOVEP_WR(X_HTX));
        put(i, 0x20 + n);
    }
    put(i, JMP(i->pc));
}

/*
 * TDE is set from reset, drops on a write and comes back; TE is no gate, and
 * TFS stays set throughout in normal mode.
 */
static void test_dsp_ssi_status(void)
{
    Board b = board_start("", false);
    Image img = { 0 };
    /* TDE and TFS; TFS alone; TDE and TFS; TE does not change TDE. */
    static const uint32_t want[] = { 0x44, 0x04, 0x44, 0x44 };

    board_enable(&b);
    reset_dsps(&b);
    image_ssi_status(&img);
    dsp_load(&b, 0, &img);
    for (unsigned int n = 0; n < ARRAY_SIZE(want); n++) {
        g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, 0), ==, want[n]);
    }
    board_quit(&b);
}

/*
 * The transmit interrupt at P:0x10: its handler sends a word to the host and
 * turns the interrupt off. The main program enables the transmitter and the
 * interrupt and sets IPR's serial port field, in either order.
 */
#define SSI_IRQ_WORD    0x5a5a5a

static void image_ssi_irq(Image *i, unsigned ipr, bool ipr_first)
{
    unsigned h = 0x50;

    i->pc = h;
    put(i, MOVEP_I(X_HTX));
    put(i, SSI_IRQ_WORD);
    put(i, MOVEP_I(X_CRB));
    put(i, 0x001000);                   /* TE, no TIE */
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x10;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, ANDI_MR(0xfc));
    if (ipr_first) {
        put(i, MOVEP_I(X_IPR));
        put(i, ipr);
    }
    put(i, MOVEP_I(X_CRB));
    put(i, 0x005000);                   /* TE and TIE */
    if (!ipr_first) {
        for (unsigned int n = 0; n < 8; n++) {
            put(i, NOP);
        }
        put(i, MOVEP_I(X_IPR));
        put(i, ipr);
    }
    put(i, JMP(i->pc));
}

/* TDE interrupts once, and only when IPR gives the port a level. */
static void test_dsp_ssi_interrupt(void)
{
    Board b = board_start("", false);
    Image first = { 0 }, late = { 0 }, off = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_ssi_irq(&first, 0x1000, true);
    image_ssi_irq(&late, 0x2000, false);
    image_ssi_irq(&off, 0, true);
    dsp_load(&b, 0, &first);
    dsp_load(&b, 1, &late);
    dsp_load(&b, 2, &off);
    settle(&b);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, SSI_IRQ_WORD);
    g_assert_true(wait_isr(&b, 1, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 1), ==, SSI_IRQ_WORD);
    settle(&b);
    g_assert_cmphex(isr(&b, 2) & ISR_RXDF, ==, 0);
    board_quit(&b);
}

/*
 * Port B pin 14 of DSP 2 is the line DSPs 0 and 1 read on their pin 14 and
 * take on IRQB. DSP 2 drives it low when HF0 is up and high when HF1 is.
 */
#define CLK_WORD        0xc10c01

static void image_pin_source(Image *i)
{
    put(i, MOVEP_I(X_PBD));
    put(i, 0x4000);
    put(i, MOVEP_I(X_PBDDR));
    put(i, 0x4000);
    put(i, JCLR(3, X_HSR));             /* HF0: drive low */
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_PBD));
    put(i, 0);
    put(i, JCLR(4, X_HSR));             /* HF1: drive high again */
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_PBD));
    put(i, 0x4000);
    put(i, JMP(i->pc));
}

/* Send PBD to the host over and over, after driving pin 14 itself if asked. */
static void image_pin_reader(Image *i, bool drive_low)
{
    unsigned loop;

    if (drive_low) {
        put(i, MOVEP_I(X_PBDDR));
        put(i, 0x4000);
    }
    loop = i->pc;
    put(i, MOVEP_RD(X_PBD));
    put(i, 0x20);
    put_wait(i, 1);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, JMP(loop));
}

/* True once DSP n has read pin 14 at the level @want. */
static bool pin_reads(Board *b, unsigned int n, unsigned int want)
{
    for (unsigned int k = 0; k < 400; k++) {
        if ((isr(b, n) & ISR_RXDF) &&
            ((get_word(b, n) >> 14) & 1) == want) {
            return true;
        }
        qtest_clock_step(b->qts, 10 * 1000);
    }
    return false;
}

static void test_dsp_pin14(void)
{
    Board b = board_start("", false);
    Image src = { 0 }, rd = { 0 }, own = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_pin_source(&src);
    image_pin_reader(&rd, false);
    image_pin_reader(&own, true);
    dsp_load(&b, 2, &src);
    dsp_load(&b, 0, &own);
    dsp_load(&b, 1, &rd);
    dsp_load(&b, 3, &rd);
    /* The line is high, and DSP 0 driving its own pin low does not move it. */
    g_assert_true(pin_reads(&b, 1, 1));
    g_assert_true(pin_reads(&b, 3, 1));
    g_assert_true(pin_reads(&b, 0, 0));
    wr(&b, DSP_PORT(2) + DSP_ICR, ICR_HF0);
    g_assert_true(pin_reads(&b, 1, 0));
    g_assert_true(pin_reads(&b, 3, 0));
    wr(&b, DSP_PORT(2) + DSP_ICR, ICR_HF0 | ICR_HF1);
    g_assert_true(pin_reads(&b, 1, 1));
    g_assert_true(pin_reads(&b, 3, 1));
    g_assert_true(pin_reads(&b, 0, 0));
    board_quit(&b);
}

/* The handler at P:0x0a tells the host; IPR's IRQB field gates it. */
static void image_clk_irq(Image *i, unsigned ipr)
{
    unsigned h = 0x50;

    i->pc = h;
    put(i, MOVEP_I(X_HTX));
    put(i, CLK_WORD);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x0a;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, ipr);
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

/* One fall of the line is one IRQB, on DSPs 0 and 1 and not on DSP 3. */
static void test_dsp_irqb_line(void)
{
    Board b = board_start("", false);
    Image on = { 0 }, off = { 0 }, src = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_clk_irq(&on, 0x30);           /* negative edge, level 1 */
    image_clk_irq(&off, 0);
    image_pin_source(&src);
    dsp_load(&b, 0, &on);
    dsp_load(&b, 1, &off);
    dsp_load(&b, 2, &src);
    dsp_load(&b, 3, &on);
    settle(&b);
    for (unsigned int n = 0; n < 4; n++) {
        g_assert_cmphex(isr(&b, n) & ISR_RXDF, ==, 0);
    }
    /* Driving the line high first, as the source did, is no edge. */
    wr(&b, DSP_PORT(2) + DSP_ICR, ICR_HF0);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, CLK_WORD);
    g_assert_cmphex(isr(&b, 1) & ISR_RXDF, ==, 0);
    g_assert_cmphex(isr(&b, 3) & ISR_RXDF, ==, 0);
    board_quit(&b);
}

#define TFS_SAMPLES     48

/* Sample SSISR back to back, then send the samples to the host. */
static void image_tfs(Image *i, uint32_t cra, uint32_t crb)
{
    put(i, MOVEP_I(X_CRA));
    put(i, cra);
    put(i, MOVEP_I(X_CRB));
    put(i, crb);
    for (unsigned int n = 0; n < TFS_SAMPLES; n++) {
        put(i, MOVEP_RD(X_SSISR));
        put(i, 0x20 + n);
    }
    for (unsigned int n = 0; n < TFS_SAMPLES; n++) {
        put_wait(i, 1);
        put(i, MOVEP_WR(X_HTX));
        put(i, 0x20 + n);
    }
    put(i, JMP(i->pc));
}

/*
 * Network mode, two slots a frame: reads see TFS set and clear, in normal
 * mode always set, whatever TDE does.
 */
static void test_dsp_ssi_tfs(void)
{
    Board b = board_start("", false);
    Image net = { 0 }, normal = { 0 };
    unsigned int set[2] = { 0, 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_tfs(&net, 0x0100, 0x0800);    /* DC 1, network mode */
    image_tfs(&normal, 0x0100, 0);
    dsp_load(&b, 0, &net);
    dsp_load(&b, 1, &normal);
    for (unsigned int n = 0; n < 2; n++) {
        for (unsigned int k = 0; k < TFS_SAMPLES; k++) {
            g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
            set[n] += (get_word(&b, n) & 4) != 0;
        }
    }
    g_assert_cmpuint(set[0], >, 0);
    g_assert_cmpuint(set[0], <, TFS_SAMPLES);
    g_assert_cmpuint(set[1], ==, TFS_SAMPLES);
    board_quit(&b);
}

/*
 * DSP 2's serial port in network mode with ten slots and transmit enabled
 * runs a frame clock of 48 kHz: ten slots a frame, one word taken per slot,
 * and one frame handed to the audio output each 1/48000 s. A DSP that stores
 * one sample in every slot gives frames of that sample; without transmit
 * enabled no frame is played.
 */
#define CLK_SAMPLE      0x123456
#define CLK_STEP_NS     (10 * 1000 * 1000)
#define CLK_FRAMES      480             /* in CLK_STEP_NS */

static void image_clock(Image *i, unsigned crb)
{
    unsigned loop;

    put(i, MOVEP_I(X_CRA));
    put(i, 0x0900);                     /* ten slots a frame */
    put(i, MOVEP_I(X_CRB));
    put(i, crb);
    loop = i->pc;
    put(i, JCLR(6, X_SSISR));           /* wait for TDE */
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_SSITX));
    put(i, CLK_SAMPLE);
    put(i, JMP(loop));
}

/* One sample a frame, written while TFS is set; zero in the other slots. */
static void image_clock_tfs(Image *i, unsigned crb)
{
    unsigned loop;

    put(i, MOVEP_I(X_CRA));
    put(i, 0x0900);
    put(i, MOVEP_I(X_CRB));
    put(i, crb);
    loop = i->pc;
    put(i, JCLR(6, X_SSISR));
    put(i, i->pc - 1);
    put(i, JSET(2, X_SSISR));
    put(i, i->pc + 5);
    put(i, MOVEP_I(X_SSITX));
    put(i, 0);
    put(i, JMP(loop));
    put(i, 0);
    put(i, MOVEP_I(X_SSITX));
    put(i, CLK_SAMPLE);
    put(i, JMP(loop));
}

static uint64_t usp_prop(Board *b, const char *name)
{
    QDict *reply = qtest_qmp(b->qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine/peripheral/usp', "
                             "'property': %s}}", name);
    QObject *value = qdict_get(reply, "return");
    uint64_t n;

    g_assert_nonnull(value);
    g_assert_true(qnum_get_try_uint(qobject_to(QNum, value), &n));
    qobject_unref(reply);
    return n;
}

static uint64_t frames_out(Board *b)
{
    return usp_prop(b, "frames-out");
}

/* The frames played in exactly CLK_STEP_NS of virtual time, and the last. */
static uint64_t clock_run(void (*image)(Image *, unsigned), unsigned crb,
                          uint32_t *last, uint32_t *right)
{
    Board b = board_start("", false);
    Image img = { 0 };
    uint64_t before, played;

    board_enable(&b);
    reset_dsps(&b);
    image(&img, crb);
    dsp_load(&b, 2, &img);
    settle(&b);
    before = frames_out(&b);
    qtest_clock_step(b.qts, CLK_STEP_NS);
    played = frames_out(&b) - before;
    *last = usp_prop(&b, "last-left");
    *right = usp_prop(&b, "last-right");
    board_quit(&b);
    return played;
}

static void test_dsp_frame_clock(void)
{
    uint32_t last, right;
    uint64_t n = clock_run(image_clock, 0x1800, &last, &right);

    /* A frame is 125 / 6 us, so 10 ms holds 480 of them, to a frame. */
    g_assert_cmpint(llabs((long long)n - CLK_FRAMES), <=, 1);
    g_assert_cmphex(last, ==, CLK_SAMPLE);
    g_assert_cmpuint(clock_run(image_clock, 0x0800, &last, &right), ==, 0);
    /* What is written while TFS is set goes out in the second slot. */
    clock_run(image_clock_tfs, 0x1800, &last, &right);
    g_assert_cmphex(last, ==, 0);
    g_assert_cmphex(right, ==, CLK_SAMPLE);
}

static void image_ssi_tx_slots(Image *i)
{
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x10;
    put(i, JSR(0x60));
    i->pc = 0x40;
    put(i, MOVEP_I(X_CRA));
    put(i, 0x0900);
    put(i, MOVEP_I(X_IPR));
    put(i, 0x1000);
    put(i, ANDI_MR(0xfc));
    put(i, MOVEP_I(X_CRB));
    put(i, 0x5800);                     /* TE, TIE, network mode */
    put_wait(i, 3);                     /* HF0: stop and report the count */
    put(i, MOVEP_I(X_CRB));
    put(i, 0);
    put(i, MOVE_X(0, REG_R0, EA_ABS));
    put(i, 0x20);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, JMP(i->pc));
    i->pc = 0x60;
    put(i, MOVE_X(1, REG_A1, EA_R0_POSTINC));
    put(i, MOVEP_I(X_SSITX));
    put(i, CLK_SAMPLE);
    put(i, RTI);
}

static void test_dsp_ssi_tx_slots(void)
{
    Board b = board_start("", false);
    Image img = { 0 };
    uint64_t frames;
    uint32_t writes;

    board_enable(&b);
    reset_dsps(&b);
    image_ssi_tx_slots(&img);
    dsp_load(&b, 2, &img);
    /*
     * A late timer dispatch must not collapse several transmit requests.
     * One hold loses fewer writes than the bounds below allow, so repeat it.
     */
    for (unsigned int n = 0; n < 8; n++) {
        qtest_clock_timers(b.qts, false);
        qtest_clock_step(b.qts, 16000);
        qtest_clock_timers(b.qts, true);
        settle(&b);
    }
    wr(&b, DSP_PORT(2) + DSP_ICR, ICR_HF0);
    g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
    writes = get_word(&b, 2);
    frames = frames_out(&b);
    g_assert_cmpuint(frames, >, 1);
    /* Slot 7 produces the frame; TX must already have fed slots 0 to 7. */
    g_assert_cmpuint(writes, >=, frames * 10 - 2);
    g_assert_cmpuint(writes, <=, frames * 10 + 8);
    board_quit(&b);
}

/*
 * A DSP that reads each word of DSP 2's receive port and its status keeps up
 * with a word a slot: ten in a row arrive with RDF set and ROE clear. Read
 * after RX, the status shows RFS for the word just read, once in the ten.
 */
#define SSI_WORDS       10

static void image_ssi_words(Image *i, bool status_first)
{
    put(i, MOVEP_I(X_CRA));
    put(i, 0x0900);                     /* ten slots a frame */
    put(i, MOVEP_I(X_CRB));
    put(i, 0x3800);                     /* RE, TE, network mode */
    for (unsigned int n = 0; n < SSI_WORDS; n++) {
        put(i, JCLR(7, X_SSISR));       /* wait for RDF */
        put(i, i->pc - 1);
        if (status_first) {
            put(i, MOVEP_RD(X_SSISR));
            put(i, 0x20 + n);
        }
        put(i, MOVEP_RD(X_SSITX));      /* the receive register */
        put(i, 0x10);
        if (!status_first) {
            put(i, MOVEP_RD(X_SSISR));
            put(i, 0x20 + n);
        }
    }
    for (unsigned int n = 0; n < SSI_WORDS; n++) {
        put_wait(i, 1);
        put(i, MOVEP_WR(X_HTX));
        put(i, 0x20 + n);
    }
    put(i, JMP(i->pc));
}

static void ssi_words(bool status_first, uint32_t *status)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_ssi_words(&img, status_first);
    dsp_load(&b, 2, &img);
    for (unsigned int n = 0; n < SSI_WORDS; n++) {
        g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
        status[n] = get_word(&b, 2);
    }
    board_quit(&b);
}

static void test_dsp_ssi_words(void)
{
    uint32_t status[SSI_WORDS];

    ssi_words(true, status);
    for (unsigned int n = 0; n < SSI_WORDS; n++) {
        g_assert_cmphex(status[n] & 0xa0, ==, 0x80);
    }
}

static void test_dsp_ssi_rfs(void)
{
    uint32_t status[SSI_WORDS];
    unsigned int set = 0;

    ssi_words(false, status);
    for (unsigned int n = 0; n < SSI_WORDS; n++) {
        set += (status[n] >> 3) & 1;
        /* TFS is set in slot 0, whose word comes when that slot is over. */
        g_assert_cmpuint((status[(n + 1) % SSI_WORDS] >> 3) & 1, ==,
                         (status[n] >> 2) & 1);
    }
    g_assert_cmpuint(set, ==, 1);
}

/*
 * No clock reaches DSPs 2 and 3. One waits for TFS to drop and then to rise,
 * with no counter, so the core parks it; only the slot timer wakes it.
 */
#define TFS_WAIT_WORD   0x7f1d03

static void image_tfs_wait(Image *i)
{
    put(i, MOVEP_I(X_CRA));
    put(i, 0x0100);
    put(i, MOVEP_I(X_CRB));
    put(i, 0x0800);
    put(i, JSET(2, X_SSISR));
    put(i, i->pc - 1);
    put(i, JCLR(2, X_SSISR));
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_HTX));
    put(i, TFS_WAIT_WORD);
    put(i, JMP(i->pc));
}

static void test_dsp_ssi_tfs_wait(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_tfs_wait(&img);
    dsp_load(&b, 2, &img);
    dsp_load(&b, 3, &img);
    for (unsigned int n = 2; n < 4; n++) {
        g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, n), ==, TFS_WAIT_WORD);
    }
    board_quit(&b);
}

/*
 * Timer mode 0, 100 counts: IPR's field (bits 17:16) at 2 takes the interrupt
 * at P:0x3c each period; at 0 none is taken and a poll of TS sees it set.
 */
#define TMR_WORD        0x7a0001
#define TMR_POLL_WORD   0x7a0002

static void image_timer(Image *i, unsigned ipr, unsigned tcsr, bool poll)
{
    unsigned h = 0x100;

    i->pc = h;
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, TMR_WORD);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x3c;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, ipr);
    put(i, MOVEP_I(X_TCR));
    put(i, 99);
    put(i, MOVEP_I(X_TCSR));
    put(i, tcsr);
    put(i, ANDI_MR(0xfc));
    if (poll) {
        put(i, JCLR(7, X_TCSR));        /* wait for TS; the read clears it */
        put(i, i->pc - 1);
        put_wait(i, 1);
        put(i, MOVEP_RD(X_TCR));
        put(i, 0x20);
        put(i, MOVEP_WR(X_HTX));
        put(i, 0x20);
        put_wait(i, 1);
        put(i, MOVEP_I(X_HTX));
        put(i, TMR_POLL_WORD);
    }
    put(i, JMP(i->pc));
}

static void test_dsp_timer(void)
{
    Board b = board_start("", true);
    Image on = { 0 }, off = { 0 }, poll = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_timer(&on, 0x020000, 0x43, false);
    image_timer(&off, 0x000000, 0x43, false);
    image_timer(&poll, 0x000000, 0x41, true);
    dsp_load(&b, 0, &on);
    dsp_load(&b, 1, &off);
    dsp_load(&b, 2, &poll);
    settle(&b);
    for (unsigned int n = 0; n < 3; n++) {
        g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, 0), ==, TMR_WORD);
    }
    g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 2), ==, 99);
    g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 2), ==, TMR_POLL_WORD);
    g_assert_cmphex(isr(&b, 1) & ISR_RXDF, ==, 0);
    g_assert_false(logged(&b, "unmodelled"));
    board_quit(&b);
}

#define SCI_WORD        0x7a0005

/* The transmit interrupt's routine sends the next byte and tells the host. */
static void image_sci(Image *i, unsigned ipr)
{
    unsigned h = 0x100;

    i->pc = h;
    put(i, MOVEP_I(0xfff4));
    put(i, 0xbf);
    put(i, MOVEP_I(X_HTX));
    put(i, SCI_WORD);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x18;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, ipr);
    put(i, MOVEP_I(0xfff2));
    put(i, 0x06b7);
    put(i, MOVEP_I(0xfff0));
    put(i, 0x1200);
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

/*
 * Smoke sends time code as 8-bit synchronous words with these register values:
 * 66 MHz over 8 x 0x6b8, so a byte takes 1.668 ms.
 */
static void test_dsp_sci_transmit(void)
{
    Board b = board_start("", true);
    Image on = { 0 }, off = { 0 };
    unsigned int sent = 0;

    board_enable(&b);
    reset_dsps(&b);
    image_sci(&on, 0x4000);
    image_sci(&off, 0);
    dsp_load(&b, 2, &on);
    dsp_load(&b, 0, &off);
    /* The first byte goes at once, and the second waits behind it. */
    for (unsigned int i = 0; i < 2; i++) {
        g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, 2), ==, SCI_WORD);
    }
    for (unsigned int us = 0; us < 166800; us += 100) {
        qtest_clock_step(b.qts, 100 * 1000);
        if (isr(&b, 2) & ISR_RXDF) {
            g_assert_cmphex(get_word(&b, 2), ==, SCI_WORD);
            sent++;
        }
    }
    g_assert_cmpuint(sent, >=, 99);
    g_assert_cmpuint(sent, <=, 101);
    g_assert_cmphex(isr(&b, 0) & ISR_RXDF, ==, 0);
    board_quit(&b);
}

#define TMR_TS_WORD     0x7a0003
#define TMR_BAD_WORD    0x7a0004
/* A long period, so no tick lands between two instructions the test runs. */
#define TMR_SLOW        0x02dc60

/* A TCSR read clears TS; mode 1 stops the timer and mode 0 restarts it. */
static void image_timer_ts(Image *i)
{
    unsigned bad[2];

    put(i, MOVEP_I(X_IPR));
    put(i, 0xffffff);                   /* bits 23:18 read back zero */
    put(i, MOVEP_RD(X_IPR));
    put(i, 0x20);
    put_wait(i, 1);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, MOVEP_I(X_IPR));
    put(i, 0);
    put(i, MOVEP_I(X_TCR));
    put(i, TMR_SLOW);
    put(i, MOVEP_I(X_TCSR));
    put(i, 0x41);
    put(i, JCLR(7, X_TCSR));
    put(i, i->pc - 1);
    put(i, JSET(7, X_TCSR));            /* the wait's read cleared TS */
    bad[0] = i->pc;
    put(i, 0);
    put(i, MOVEP_I(X_TCSR));
    put(i, 0x49);
    put(i, REP_I(1000));
    put(i, NOP);
    put(i, JSET(7, X_TCSR));            /* no period in mode 1 */
    bad[1] = i->pc;
    put(i, 0);
    put(i, MOVEP_I(X_TCSR));
    put(i, 0x41);
    put(i, JCLR(7, X_TCSR));
    put(i, i->pc - 1);
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, TMR_TS_WORD);
    put(i, JMP(i->pc));
    i->w[bad[0]] = i->w[bad[1]] = i->pc;
    put(i, MOVEP_I(X_HTX));
    put(i, TMR_BAD_WORD);
    put(i, JMP(i->pc));
}

/* The interrupt handler's first read of TCSR sees TS already clear. */
static void image_timer_ack(Image *i)
{
    unsigned h = 0x100;

    i->pc = h;
    put(i, MOVEP_RD(X_TCSR));
    put(i, 0x20);
    put_wait(i, 1);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x3c;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, 0x020000);
    put(i, MOVEP_I(X_TCR));
    put(i, TMR_SLOW);
    put(i, MOVEP_I(X_TCSR));
    put(i, 0x43);
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

static void test_dsp_timer_ts(void)
{
    Board b = board_start("", true);
    Image ts = { 0 }, ack = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_timer_ts(&ts);
    image_timer_ack(&ack);
    dsp_load(&b, 0, &ts);
    dsp_load(&b, 1, &ack);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, 0x03ffff);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, TMR_TS_WORD);
    g_assert_true(logged(&b, "timer mode 1 is unmodelled"));
    for (unsigned int n = 0; n < 3; n++) {
        g_assert_true(wait_isr(&b, 1, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, 1) & 0x80, ==, 0);
    }
    board_quit(&b);
}

/*
 * A DSP waiting on a shared cell wakes when another DSP writes it. DSP 3
 * reads Y:0xf010 in a loop until it is nonzero, which the model detects and
 * sleeps; DSP 2 writes the host's word to it, and DSP 3 then tells the host.
 * Nothing else wakes a sleeper here: no clock edge reaches DSP 3.
 */
#define WAKE_WORD       0x5a5a01

static void image_spin(Image *i)
{
    unsigned loop = i->pc;

    put(i, MOVE_Y(1, REG_A1, EA_ABS));
    put(i, 0xf010);
    put(i, TST_A);
    put(i, JEQ(loop));
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, WAKE_WORD);
    put(i, JMP(i->pc));
}

static void image_poke(Image *i)
{
    put_wait(i, 0);
    put(i, MOVEP_RD(X_HTX));
    put(i, 0x20);
    put(i, MOVE_X(1, REG_A1, EA_ABS));
    put(i, 0x20);
    put(i, MOVE_Y(0, REG_A1, EA_ABS));
    put(i, 0xf010);
    put(i, JMP(i->pc));
}

/*
 * DSP 2 changes one shared cell, which wakes DSP 3 for one instruction, and
 * long after sets the cell DSP 3 waits on. DSP 3 must not go back to sleep.
 */
static void image_poke_late(Image *i)
{
    unsigned loop = i->pc;

    put_wait(i, 0);
    put(i, MOVEP_RD(X_HTX));
    put(i, 0x20);
    put(i, MOVE_X(1, REG_A1, EA_ABS));
    put(i, 0x20);
    put(i, MOVE_Y(0, REG_A1, EA_ABS));
    put(i, 0xf012);
    put(i, REP_I(1500));
    put(i, NOP);
    put(i, MOVE_Y(0, REG_A1, EA_ABS));
    put(i, 0xf010);
    put(i, JMP(loop));
}

static void test_dsp_wake_stale_read(void)
{
    Board b = board_start("", false);
    Image spin = { 0 }, poke = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_spin(&spin);
    image_poke_late(&poke);
    dsp_load(&b, 3, &spin);
    dsp_load(&b, 2, &poke);
    settle(&b);
    qtest_clock_step(b.qts, 10 * 1000 * 1000);
    send_word(&b, 2, 0x123456);
    g_assert_true(wait_isr(&b, 3, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 3), ==, WAKE_WORD);
    board_quit(&b);
}

/*
 * DSP 2 sets the cell DSP 3 waits on and clears it a few cycles later, as the
 * shipped programs hand a frame on. DSP 3 must see it set.
 */
static void check_wake_pulse(const char *args)
{
    Board b = board_start(args, false);
    Image spin = { 0 }, pulse = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_spin(&spin);
    put_wait(&pulse, 0);
    put(&pulse, MOVE_X(1, REG_A1, EA_ABS));
    put(&pulse, X_HTX);
    put(&pulse, MOVE_Y(0, REG_A1, EA_ABS));
    put(&pulse, 0xf010);
    put(&pulse, CLR_A);
    put(&pulse, MOVE_Y(0, REG_A1, EA_ABS));
    put(&pulse, 0xf010);
    put(&pulse, JMP(pulse.pc));
    dsp_load(&b, 3, &spin);
    dsp_load(&b, 2, &pulse);
    settle(&b);
    send_word(&b, 2, 0x123456);
    g_assert_true(wait_isr(&b, 3, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 3), ==, WAKE_WORD);
    board_quit(&b);
}

static void test_dsp_wake_pulse(void)
{
    check_wake_pulse("");
}

/*
 * DSP 0 fills its transmit path, so its host status reads 0, and waits for
 * that register to change. The host wakes it for one instruction, the read,
 * and then sets HF0: the DSP must read again rather than go back to sleep.
 */
static void test_dsp_wake_stale_status(void)
{
    Board b = board_start("", false);
    Image i = { 0 };
    unsigned loop;

    put(&i, JSET(4, X_HSR));            /* HF1 is still up from the load */
    put(&i, i.pc - 1);
    put(&i, MOVEP_I(X_HTX));
    put(&i, 1);
    put_wait(&i, 1);
    put(&i, MOVEP_I(X_HTX));
    put(&i, 2);
    loop = i.pc;
    put(&i, MOVE_X(1, REG_A1, EA_ABS));
    put(&i, X_HSR);
    put(&i, TST_A);
    put(&i, JEQ(loop));
    put(&i, MOVEP_I(X_HCR));
    put(&i, 0x08);                      /* HF2, which the host sees */
    put(&i, JMP(i.pc));

    board_enable(&b);
    reset_dsps(&b);
    dsp_load(&b, 0, &i);
    settle(&b);
    g_assert_cmphex(isr(&b, 0) & (ISR_RXDF | ISR_HF2), ==, ISR_RXDF);
    wr(&b, DSP_PORT(0) + DSP_ICR, 0);
    qtest_clock_step(b.qts, 30);
    wr(&b, DSP_PORT(0) + DSP_ICR, ICR_HF0);
    g_assert_true(wait_isr(&b, 0, ISR_HF2, ISR_HF2));
    board_quit(&b);
}

static void test_dsp_wake(void)
{
    Board b = board_start("", true);
    Image spin = { 0 }, poke = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_spin(&spin);
    image_poke(&poke);
    dsp_load(&b, 3, &spin);
    dsp_load(&b, 2, &poke);
    settle(&b);
    qtest_clock_step(b.qts, 10 * 1000 * 1000);
    g_assert_cmphex(isr(&b, 3) & ISR_RXDF, ==, 0);
    send_word(&b, 2, 0x123456);
    g_assert_true(wait_isr(&b, 3, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 3), ==, WAKE_WORD);
    board_quit(&b);
}

/*
 * DSP 2 sends command words to the box and forwards every reply to the host
 * from the receive interrupt at P:0x0c. Words are box address (bits 15:11),
 * command (10:8) and data, in the 24-bit register's top 16 bits.
 */
#define BOX_WORD(a, c)  (((a) << 11 | (c) << 8) << 8)

static void ssi_send(Image *i, uint32_t w)
{
    put(i, JCLR(6, X_SSISR));           /* wait for TDE */
    put(i, i->pc - 1);
    put(i, MOVEP_I(X_SSITX));
    put(i, w);
}

/*
 * A word leaves the port in 64 cycles of the DSP's own time. The program
 * sends words for ever and polls TDE 40 times for each, over 160 cycles but
 * far less than one run of the core. The pause before each word lets the
 * runs grow to full length. If a poll runs out it tells the host.
 */
static void test_ssi_tde_within_a_run(void)
{
    Board b = board_start("", false);
    Image i = { 0 };
    unsigned sent = 0x100, loop = i.pc;

    put(&i, REP_I(1500));
    put(&i, NOP);
    put(&i, MOVEP_I(X_SSITX));
    put(&i, 0x123456);
    for (unsigned int n = 0; n < 40; n++) {
        put(&i, JSET(6, X_SSISR));
        put(&i, sent);
    }
    put(&i, MOVEP_I(X_HTX));
    put(&i, 0xbad);
    put(&i, JMP(i.pc));
    i.pc = sent;
    put(&i, MOVEP_I(X_HCR));
    put(&i, 0x08);                      /* HF2: a word went */
    put(&i, JMP(loop));

    board_enable(&b);
    reset_dsps(&b);
    dsp_load(&b, 1, &i);
    qtest_clock_step(b.qts, 5 * 1000 * 1000);
    g_assert_cmphex(isr(&b, 1) & (ISR_RXDF | ISR_HF2), ==, ISR_HF2);
    board_quit(&b);
}

/*
 * A program that answers each TDE interrupt with a word gets one interrupt
 * per word, however the model slices its time.
 */
static void check_ssi_rate(uint32_t crb, unsigned int per_ms)
{
    Board b = board_start("", false);
    Image i = { 0 };
    uint32_t before, words;

    put(&i, JMP(0x40));
    i.pc = 0x10;                        /* the SSI's transmit vector */
    put(&i, 0x08dfef);                  /* MOVEP Y:(R7)+,X:SSITX */
    put(&i, 0x205800);                  /* MOVE (R0)+ */
    i.pc = 0x40;
    put(&i, 0x300000);                  /* MOVE #0,R0 */
    put(&i, MOVEP_I(X_IPR));
    put(&i, 0x3000);
    put(&i, MOVEP_I(X_CRB));
    put(&i, crb | 0x5000);              /* TIE, TE */
    put(&i, ANDI_MR(0xfc));
    put_wait(&i, 0);
    put(&i, MOVEP_RD(X_HTX));
    put(&i, 0x20);
    put(&i, 0x08d02b);                  /* MOVEP R0,X:HTX */
    put(&i, JMP(i.pc - 5));

    board_enable(&b);
    reset_dsps(&b);
    dsp_load(&b, 1, &i);
    put_word(&b, 1, 0);
    g_assert_true(wait_isr(&b, 1, ISR_RXDF, ISR_RXDF));
    before = get_word(&b, 1);
    qtest_clock_step(b.qts, 1000 * 1000);
    put_word(&b, 1, 0);
    g_assert_true(wait_isr(&b, 1, ISR_RXDF, ISR_RXDF));
    words = get_word(&b, 1) - before;
    g_assert_cmpuint(words, >=, per_ms * 94 / 100);
    g_assert_cmpuint(words, <=, per_ms + 60);   /* the last poll steps on */
    board_quit(&b);
}

/* Its own clock: 64 cycles a word. The converter's: six words at 48 kHz. */
static void test_ssi_tde_interrupt_rate(void)
{
    check_ssi_rate(0x20, 521);
    check_ssi_rate(0, 288);
}

/* A call as a loop's last instruction: its return ends the pass. */
static void test_dsp_call_ends_loop(void)
{
    Board b = board_start("", false);
    Image i = { 0 };

    put(&i, 0x300000);                  /* MOVE #0,R0 */
    put(&i, 0x060380);                  /* DO #3,LA */
    put(&i, i.pc + 3);
    put(&i, NOP);
    put(&i, 0x0bf080);                  /* JSR >$80 */
    put(&i, 0x80);
    put(&i, 0x08d02b);                  /* MOVEP R0,X:HTX */
    put(&i, JMP(i.pc));
    i.pc = 0x80;
    put(&i, 0x205800);                  /* MOVE (R0)+ */
    put(&i, 0x00000c);                  /* RTS */

    board_enable(&b);
    reset_dsps(&b);
    dsp_load(&b, 3, &i);
    g_assert_true(wait_isr(&b, 3, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 3), ==, 3);
    board_quit(&b);
}

#define THREADS "-global sgi-sonic-usp.dsp-thread=on"

static void test_dsp_thread_command(void)
{
    check_command_after_word(THREADS, 300);
}

static void test_dsp_thread_pulse(void)
{
    for (unsigned int i = 0; i < 20; i++) {
        check_wake_pulse(THREADS);
    }
}

/* The DSPs on their own threads, with the host at all four ports meanwhile. */
static void test_dsp_thread(void)
{
    Board b = board_start(THREADS, false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    image_echo(&img);
    for (unsigned int n = 0; n < 4; n++) {
        dsp_load(&b, n, &img);
        g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, n), ==, 0xc0ffee);
    }
    for (unsigned int i = 0; i < 500; i++) {
        for (unsigned int n = 0; n < 4; n++) {
            g_assert_true(wait_isr(&b, n, ISR_TRDY, ISR_TRDY));
            put_word(&b, n, i << 8 | n);
        }
        for (unsigned int n = 0; n < 4; n++) {
            g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
            g_assert_cmphex(get_word(&b, n), ==, i << 8 | n);
        }
        if (i % 100 == 99) {
            reset_dsps(&b);
            for (unsigned int n = 0; n < 4; n++) {
                dsp_load(&b, n, &img);
                g_assert_true(wait_isr(&b, n, ISR_RXDF, ISR_RXDF));
                g_assert_cmphex(get_word(&b, n), ==, 0xc0ffee);
            }
        }
    }
    board_quit(&b);
}

#define MISC_COMMAND_MODE 0x08

/* Three stages, the host moving the board's command mode between them. */
static void image_box(Image *i)
{
    unsigned h = 0x100;                 /* above the long main program */

    i->pc = h;
    put(i, MOVEP_RD(X_SSITX));
    put(i, 0x20);
    put_wait(i, 1);
    put(i, MOVEP_WR(X_HTX));
    put(i, 0x20);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x0c;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, 0x3000);
    put(i, MOVEP_I(X_CRB));
    put(i, 0xb000);                     /* RIE, RE, TE */
    put(i, ANDI_MR(0xfc));
    /* Command mode off: a zero word does not turn it on. */
    ssi_send(i, BOX_WORD(1, 1));
    ssi_send(i, 0);
    ssi_send(i, BOX_WORD(1, 1));
    ssi_send(i, 0);                     /* the sends above have all replied */
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, 0xfeed01);
    put_wait(i, 0);
    put(i, MOVEP_RD(X_HTX));
    put(i, 0x21);
    /* On: identify the box and an empty address; the rest are silent. */
    ssi_send(i, BOX_WORD(1, 1));        /* 144 << 1 */
    ssi_send(i, BOX_WORD(2, 1));
    ssi_send(i, BOX_WORD(1, 3));
    ssi_send(i, BOX_WORD(1, 6));
    ssi_send(i, BOX_WORD(1, 4));
    ssi_send(i, 0);
    ssi_send(i, BOX_WORD(1, 1));
    ssi_send(i, 0);
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, 0xfeed02);
    put_wait(i, 0);
    put(i, MOVEP_RD(X_HTX));
    put(i, 0x21);
    /* Off again. */
    ssi_send(i, BOX_WORD(1, 1));
    ssi_send(i, 0);
    put_wait(i, 1);
    put(i, MOVEP_I(X_HTX));
    put(i, 0xfeed03);
    put(i, JMP(i->pc));
}

/*
 * Identify returns the box type shifted left while command mode (misc bit 3)
 * is on; other commands get no word back and no log line.
 */
static void test_dsp_ssi_box(void)
{
    Board b = board_start("", true);
    Image img = { 0 };
    static const uint32_t want[] = {
        0xfeed01, 0x012000, 0, 0x012000, 0xfeed02, 0xfeed03
    };

    board_enable(&b);
    reset_dsps(&b);
    image_box(&img);
    dsp_load(&b, 2, &img);
    for (unsigned int n = 0; n < ARRAY_SIZE(want); n++) {
        g_assert_true(wait_isr(&b, 2, ISR_RXDF, ISR_RXDF));
        g_assert_cmphex(get_word(&b, 2), ==, want[n]);
        if (n == 0) {
            wr(&b, CSR_MISC, MISC_COMMAND_MODE);
            send_word(&b, 2, 0);
        } else if (n == 4) {
            wr(&b, CSR_MISC, 0);
            send_word(&b, 2, 0);
        }
    }
    g_assert_false(logged(&b, "unmodelled"));
    board_quit(&b);
}

/*
 * The RESET instruction resets the host interface as a hardware reset does
 * (printed p. 10-15): ICR clears, CVR and IVR go back to 0x12 and 0x0f.
 */
#define RESET_INSN      0x000084u

static void test_dsp_reset_instruction(void)
{
    Board b = board_start("", false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    put_wait(&img, 3);                  /* host HF0 up */
    put(&img, RESET_INSN);
    put(&img, MOVEP_I(X_HTX));
    put(&img, 0xc0ffee);
    put(&img, JMP(img.pc));
    dsp_load(&b, 0, &img);
    settle(&b);
    wr(&b, DSP_PORT(0) + DSP_IVR, 0x33);
    wr(&b, DSP_PORT(0) + DSP_CVR, 0x05);
    wr(&b, DSP_PORT(0) + DSP_ICR, ICR_HF0);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_IVR), ==, 0x33);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_ICR), ==, ICR_HF0);
    g_assert_true(wait_isr(&b, 0, ISR_RXDF, ISR_RXDF));
    g_assert_cmphex(get_word(&b, 0), ==, 0xc0ffee);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_ICR), ==, 0);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_CVR), ==, 0x12);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_IVR), ==, 0x0f);
    board_quit(&b);
}

/*
 * A host command whose vector is the receive or transmit interrupt's (CVR
 * HV 0x10, 0x11) is not taken, and is logged.
 */
static void test_dsp_command_vector_clash(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    wr(&b, DSP_PORT(0) + DSP_CVR, (CVR_HC | 0x10));
    settle(&b);
    g_assert_cmphex(rd(&b, DSP_PORT(0) + DSP_CVR), ==, 0x90);
    g_assert_true(logged(&b, "DSP 0: host command vector 0x20 shares"));
    /* A write without HC drops it; another vector then works. */
    wr(&b, DSP_PORT(0) + DSP_CVR, CMD_WX);
    check_host_command(&b, 0);
    board_quit(&b);
}

/* The bus control register comes out of reset at 0xffff (printed p. 8-27). */
static void test_dsp_bcr_reset(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    g_assert_cmphex(mon_read(&b, 0, false, 0xfffe), ==, 0xffff);
    board_quit(&b);
}

/* ------------------------------------------------------------------ */
/* The SCSI controller                                                 */
/* ------------------------------------------------------------------ */

/* The library's controller set-up on the path that has configuration 3. */
static void scsi_init(Board *b)
{
    sw(b, S_CMD, 0);
    sw(b, S_CMD, S_CMD_RESET);
    sw(b, S_CMD, 0);
    sw(b, S_CFG3, 1);
    g_assert_cmpuint(sr(b, S_CFG3), !=, 0);
    sw(b, S_CCF, 0);
    sw(b, S_CFG1, 6);
    sw(b, S_INTR, 24);
    sw(b, S_CFG3, 3);
    sw(b, S_CFG2, 0x40);
    sw(b, S_CMD, S_CMD_ENSEL);
}

/*
 * The library's probe of configuration 3: write 1 and read it back nonzero,
 * which the page needs for the second initialisation path. The registers it
 * writes keep their values, the transfer count has three bytes, and reset
 * control bit 2 touches none of them.
 */
static void test_scsi_registers(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    scsi_init(&b);
    g_assert_cmpuint(sr(&b, S_CFG3), ==, 3);
    g_assert_cmpuint(sr(&b, S_CFG2), ==, 0x40);
    g_assert_cmpuint(sr(&b, S_CFG1), ==, 6);
    sw(&b, S_TCL, 0x34);
    sw(&b, S_TCM, 0x12);
    sw(&b, S_TCH, 0x56);
    /* A read is the running count, loaded when a DMA command starts. */
    g_assert_cmpuint(sr(&b, S_TCL), ==, 0);
    sw(&b, S_CMD, 0xc2);        /* select with ATN, DMA: waits for DMA */
    g_assert_cmpuint(sr(&b, S_TCL), ==, 0x34);
    g_assert_cmpuint(sr(&b, S_TCM), ==, 0x12);
    g_assert_cmpuint(sr(&b, S_TCH), ==, 0x56);
    wr(&b, CSR_RESET, 0x04);
    wr(&b, CSR_RESET, 0);
    g_assert_cmpuint(sr(&b, S_CFG3), ==, 3);
    g_assert_cmpuint(sr(&b, S_TCL), ==, 0x34);
    board_quit(&b);
}

/*
 * The library's register self-test as the page lists it: command 0x45, a
 * status that reads zero the second time, empty FIFO flags after a flush,
 * 15 bytes in with the flags counting up, and the same 15 out in order with
 * the flags counting down.
 */
static void test_scsi_self_test(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    scsi_init(&b);
    sw(&b, S_CMD, S_CMD_DISSEL);
    qtest_clock_step(b.qts, 10 * 1000 * 1000);
    sr(&b, S_INTR);
    sw(&b, S_CFG1, sr(&b, S_CFG1) | S_CFG1_NOREPORT);
    sw(&b, S_CMD, S_CMD_FLUSH);
    sr(&b, S_STAT);
    sr(&b, S_SEQ);
    g_assert_cmphex(sr(&b, S_STAT), ==, 0);
    for (unsigned int round = 0; round < 3; round++) {
        if (round) {
            sw(&b, S_CMD, S_CMD_FLUSH);
        }
        g_assert_cmpuint(sr(&b, S_FLAGS) & 0x1f, ==, 0);
        for (unsigned int i = 0; i < 15; i++) {
            sw(&b, S_FIFO, 0xf0 - 15 * i);
            g_assert_cmpuint(sr(&b, S_FLAGS) & 0x1f, ==, i + 1);
        }
        for (unsigned int i = 0; i < 15; i++) {
            g_assert_cmphex(sr(&b, S_FIFO), ==, 0xf0 - 15 * i);
            g_assert_cmpuint(sr(&b, S_FLAGS) & 0x1f, ==, 14 - i);
        }
    }
    board_quit(&b);
}

/*
 * A SCSI bus reset raises the controller's interrupt unless configuration 1
 * bit 6 disables the report. Interrupt status bit 4 of the control block
 * follows the controller, the board line follows it when enabled, and
 * reading the controller's interrupt register releases both.
 */
static void test_scsi_interrupt(void)
{
    Board b = board_start("", false);

    board_enable(&b);
    scsi_init(&b);
    wr(&b, CSR_MISC, 0x01);
    g_assert_cmphex(rd(&b, CSR_INT_STATUS), ==, 0);
    g_assert_false(bridge_pin(&b));
    sw(&b, S_CFG1, 6 | S_CFG1_NOREPORT);
    sw(&b, S_CMD, S_CMD_BUSRESET);
    g_assert_cmphex(rd(&b, CSR_INT_STATUS), ==, 0);
    g_assert_false(bridge_pin(&b));
    sw(&b, S_CFG1, 6);
    sw(&b, S_CMD, S_CMD_BUSRESET);
    g_assert_cmphex(rd(&b, CSR_INT_STATUS), ==, 0x10);
    g_assert_true(bridge_pin(&b));
    g_assert_cmphex(sr(&b, S_STAT) & 0x80, ==, 0x80);
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_RST);
    g_assert_cmphex(rd(&b, CSR_INT_STATUS), ==, 0);
    g_assert_false(bridge_pin(&b));
    g_assert_cmphex(sr(&b, S_STAT), ==, 0);
    /* The board enable gates the line, not the status bit. */
    sw(&b, S_CMD, S_CMD_BUSRESET);
    wr(&b, CSR_MISC, 0);
    g_assert_cmphex(rd(&b, CSR_INT_STATUS), ==, 0x10);
    g_assert_false(bridge_pin(&b));
    board_quit(&b);
}

/*
 * The controller drives a SCSI bus: selecting an ID with a disk on it
 * completes, and one without it times out. A DMA command is logged, as the
 * page leaves the data path unknown.
 */
static void test_scsi_bus(void)
{
    Board b = board_start(" -blockdev driver=null-co,node-name=d0,"
                          "size=1048576 -device scsi-hd,bus=scsi.0,"
                          "drive=d0,scsi-id=2", true);

    board_enable(&b);
    scsi_init(&b);
    for (unsigned int id = 3; id >= 2; id--) {
        sw(&b, S_STAT, id);
        sw(&b, S_FIFO, 0x80);           /* identify message */
        for (unsigned int i = 0; i < 6; i++) {
            sw(&b, S_FIFO, 0);          /* TEST UNIT READY */
        }
        sw(&b, S_CMD, S_CMD_SELATN);
        qtest_clock_step(b.qts, 1000 * 1000);
        g_assert_cmphex(sr(&b, S_INTR) & (S_INTR_BS | S_INTR_FC | S_INTR_DC),
                        ==, id == 2 ? S_INTR_BS | S_INTR_FC : S_INTR_DC);
        sw(&b, S_CMD, S_CMD_FLUSH);
    }
    board_quit(&b);
}

#define S_DISK "-blockdev driver=null-co,node-name=d0,size=1048576 " \
               "-device scsi-hd,bus=scsi.0,drive=d0,scsi-id=2"
#define INQUIRY_LEN 36

/* Select the disk, send INQUIRY and start the data-in transfer with DMA. */
static void scsi_inquiry(Board *b)
{
    scsi_init(b);
    sw(b, S_STAT, 2);
    sw(b, S_FIFO, 0x80);                /* identify message */
    sw(b, S_FIFO, 0x12);
    for (unsigned int i = 0; i < 3; i++) {
        sw(b, S_FIFO, 0);
    }
    sw(b, S_FIFO, INQUIRY_LEN);
    sw(b, S_FIFO, 0);
    sw(b, S_CMD, S_CMD_SELATN);
    qtest_clock_step(b->qts, 1000 * 1000);
    g_assert_cmphex(sr(b, S_INTR) & (S_INTR_BS | S_INTR_FC),
                    ==, S_INTR_BS | S_INTR_FC);
    /* As the library does here: the disk stays selected. */
    wr(b, CSR_RESET, 0x04);
    wr(b, CSR_RESET, 0);
    sw(b, S_TCL, INQUIRY_LEN);
    sw(b, S_TCM, 0);
    sw(b, S_CMD, S_CMD_TI | S_CMD_DMA);
}

/*
 * The library ends a command with plain transfers, not with the command
 * complete sequence: one takes the status byte, the next the message.
 */
static void test_scsi_status_by_transfer(void)
{
    Board b = board_start(" " S_DISK, true);

    board_enable(&b);
    scsi_init(&b);
    sw(&b, S_STAT, 2);
    for (unsigned int i = 0; i < 6; i++) {
        sw(&b, S_FIFO, 0);              /* TEST UNIT READY */
    }
    sw(&b, S_CMD, S_CMD_SEL);
    qtest_clock_step(b.qts, 1000 * 1000);
    g_assert_cmphex(sr(&b, S_STAT) & 0x07, ==, 3);      /* status phase */
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_BS | S_INTR_FC);
    sw(&b, S_CMD, S_CMD_FLUSH);

    sw(&b, S_CMD, S_CMD_TI);
    g_assert_cmphex(sr(&b, S_STAT) & 0x87, ==, 0x87);   /* message in */
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_BS);
    g_assert_cmpuint(sr(&b, S_FLAGS) & 0x1f, ==, 1);
    g_assert_cmphex(sr(&b, S_FIFO), ==, 0x02);  /* check condition: a reset */

    sw(&b, S_CMD, S_CMD_TI);
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_FC);
    g_assert_cmpuint(sr(&b, S_FLAGS) & 0x1f, ==, 1);
    g_assert_cmphex(sr(&b, S_FIFO), ==, 0x00);  /* command complete */

    sw(&b, S_CMD, S_CMD_MSGACC);
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_DC);
    board_quit(&b);
}

/* A command without data: 0, or the status byte it ends with. */
static uint8_t scsi_no_data(Board *b)
{
    uint8_t status;

    sw(b, S_STAT, 2);
    for (unsigned int i = 0; i < 6; i++) {
        sw(b, S_FIFO, 0);               /* TEST UNIT READY */
    }
    sw(b, S_CMD, S_CMD_SEL);
    qtest_clock_step(b->qts, 1000 * 1000);
    sr(b, S_INTR);
    sw(b, S_CMD, S_CMD_FLUSH);
    sw(b, S_CMD, S_CMD_TI);
    sr(b, S_INTR);
    status = sr(b, S_FIFO);
    sw(b, S_CMD, S_CMD_TI);
    sr(b, S_INTR);
    sr(b, S_FIFO);
    sw(b, S_CMD, S_CMD_MSGACC);
    sr(b, S_INTR);
    return status;
}

static void scsi_data_transfer(Board *b, unsigned int bytes)
{
    sw(b, S_TCH, 0);
    sw(b, S_TCM, bytes >> 8);
    sw(b, S_TCL, bytes & 0xff);
    sw(b, S_CMD, S_CMD_TI | S_CMD_DMA);
}

/* Start a DMA transfer of a READ(10) or WRITE(10)'s first bytes. */
static void scsi_start_blocks(Board *b, uint8_t opcode, uint8_t blocks,
                              unsigned int bytes)
{
    const uint8_t cdb[10] = { opcode, [8] = blocks };

    scsi_init(b);
    scsi_no_data(b);                    /* takes the unit attention */
    g_assert_cmphex(scsi_no_data(b), ==, 0);
    sw(b, S_STAT, 2);
    sw(b, S_FIFO, 0x80);
    for (unsigned int i = 0; i < sizeof(cdb); i++) {
        sw(b, S_FIFO, cdb[i]);
    }
    sw(b, S_CMD, S_CMD_SELATN);
    for (unsigned int i = 0; i < 1000 && !(sr(b, S_STAT) & 0x80); i++) {
        qtest_clock_step(b->qts, 1000 * 1000);
        g_usleep(1000);                 /* the disk answers in its own time */
    }
    g_assert_cmphex(sr(b, S_STAT) & 0x87, ==,
                    opcode == 0x28 ? 0x81 : 0x80);      /* data in or out */
    sr(b, S_INTR);
    wr(b, CSR_RESET, 0x04);
    wr(b, CSR_RESET, 0);
    scsi_data_transfer(b, bytes);
}

static void scsi_read_block(Board *b)
{
    scsi_start_blocks(b, 0x28, 1, 512);
}

/* The disk answers in the host's own time. */
static void scsi_wait_irq(Board *b)
{
    for (unsigned int i = 0; i < 1000 && !(sr(b, S_STAT) & 0x80); i++) {
        qtest_clock_step(b->qts, 1000 * 1000);
        g_usleep(1000);
    }
}

/*
 * The library starts the DSP on a transfer before the controller. A word that
 * comes early waits in the FIFO, and IRQA waits for the controller.
 */
static void test_scsi_write_ahead(void)
{
    Board b = board_start(" " S_DISK, true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    mon_write(&b, 0, false, 0x20, 0);
    mon_write_p(&b, 0, 0x08, 0x0abf01);     /* bclr #1,x:$ffff masks IRQA */
    mon_write_p(&b, 0, 0x09, 0x0a2020);     /* bset #0,x:$20 */
    scsi_start_blocks(&b, 0x2a, 2, 512);
    for (unsigned int block = 0; block < 2; block++) {
        for (unsigned int i = block; i < 256; i++) {
            g_assert_cmphex(sr(&b, S_STAT) & 0x80, ==, 0);
            mon_write(&b, 0, false, 0xc000, i << 8);
            settle(&b);
        }
        scsi_wait_irq(&b);
        g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_BS);
        if (!block) {
            mon_write(&b, 0, false, 0xc000, 0);
            mon_write(&b, 0, false, 0xffff,
                      mon_read(&b, 0, false, 0xffff) | 2);
            settle(&b);
            g_assert_cmphex(mon_read(&b, 0, false, 0x20), ==, 0);
            sw(&b, S_CMD, S_CMD_FLUSH);
            scsi_data_transfer(&b, 512);
            settle(&b);
            g_assert_cmphex(mon_read(&b, 0, false, 0x20), ==, 1);
        }
    }
    board_quit(&b);
}

/*
 * The FIFO behind the port holds 1024 bytes. The controller fills it and
 * reports the end of the transfer before the DSP has read a word, which the
 * library waits for before it fetches the last of a transfer. Reset control
 * bit 2 empties it.
 */
static void test_scsi_fifo(void)
{
    Board b = board_start(" " S_DISK, true);

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    scsi_read_block(&b);
    scsi_wait_irq(&b);
    g_assert_cmpuint(sr(&b, S_TCM), ==, 0);
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_BS);

    scsi_inquiry(&b);
    for (unsigned int i = 0; i < 4; i++) {
        mon_read(&b, 0, false, 0xc000);
    }
    g_assert_cmphex(mon_read(&b, 0, false, 0xc000), ==, 0x514500);  /* "QE" */
    wr(&b, CSR_RESET, 0x04);
    wr(&b, CSR_RESET, 0);
    g_assert_cmphex(mon_read(&b, 0, false, 0xc000), ==, 0);
    board_quit(&b);
}

/*
 * The first DSP's X:0xc000 is the controller's data port, and so is X:0xcfff,
 * which the library names for transfers. One move takes two
 * bytes into bits 23:8, the first byte in bits 23:16, and the controller
 * counts both off.
 */
static void test_scsi_data_port(void)
{
    Board b = board_start(" " S_DISK, true);
    uint8_t data[INQUIRY_LEN];

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    scsi_inquiry(&b);
    for (unsigned int i = 0; i < INQUIRY_LEN; i += 2) {
        uint32_t w = mon_read(&b, 0, false, i & 2 ? 0xcfff : 0xc000);

        g_assert_cmphex(w & 0xff, ==, 0);
        data[i] = w >> 16;
        data[i + 1] = w >> 8;
    }
    g_assert_cmphex(data[0] & 0x1f, ==, 0);     /* a disk */
    g_assert_cmpmem(&data[8], 8, "QEMU    ", 8);
    g_assert_cmpuint(sr(&b, S_TCL), ==, 0);
    board_quit(&b);
}

/*
 * With miscellaneous control bit 1 set, a read by DSP 0 at X:0xc000 plus a
 * column moves the controller's next word into that dynamic RAM cell. Column
 * reads at 0xe000, which the audio loop makes meanwhile, move nothing.
 */
static void test_scsi_dram(void)
{
    Board b = board_start(" " S_DISK, true);
    unsigned int left;

    board_enable(&b);
    reset_dsps(&b);
    dsp_load_monitor(&b, 0);
    settle(&b);
    dram_row(&b, 0, 5);
    scsi_inquiry(&b);
    left = sr(&b, S_TCL);
    g_assert_cmphex(dram_get(&b, 0, 4), ==, 0);
    g_assert_cmphex(sr(&b, S_TCL), ==, left);
    wr(&b, CSR_MISC, 0x02);
    for (unsigned int col = 0; col < INQUIRY_LEN / 2; col++) {
        dram_get(&b, 0, col);
        mon_read(&b, 0, false, 0xc000 + col);
    }
    wr(&b, CSR_MISC, 0);
    g_assert_cmpuint(sr(&b, S_TCL), ==, 0);
    g_assert_cmphex(dram_get(&b, 0, 4), ==, 0x514500);     /* "QE" */
    g_assert_cmphex(dram_get(&b, 0, 5), ==, 0x4d5500);     /* "MU" */
    g_assert_cmphex(dram_get(&b, 0, 7), ==, 0x202000);
    board_quit(&b);
}

/* DSP 0 alone has static RAM at 0xc000 to 0xcfff, the same cells in X and Y. */
static void test_dsp_static_ram(void)
{
    Board b = board_start("", true);

    board_enable(&b);
    all_monitors(&b);
    mon_write(&b, 0, true, 0xc010, 0x123456);
    g_assert_cmphex(mon_read(&b, 0, false, 0xc010), ==, 0x123456);
    mon_write(&b, 0, true, 0xcfff, 0x654321);
    g_assert_cmphex(mon_read(&b, 0, true, 0xcfff), ==, 0x654321);
    mon_write(&b, 1, true, 0xc010, 0x111111);
    g_assert_cmphex(mon_read(&b, 1, true, 0xc010), ==, 0);
    g_assert_cmphex(mon_read(&b, 0, true, 0xc010), ==, 0x123456);
    board_quit(&b);
}

/* The controller's DMA request is a level interrupt on IRQA of DSP 0. */
static void image_irqa(Image *i, unsigned ipr)
{
    unsigned h = 0x50;

    i->pc = h;
    put(i, MOVEP_I(X_HTX));
    put(i, 0xa1a1a1);
    put(i, RTI);
    i->pc = 0;
    put(i, JMP(0x40));
    i->pc = 0x08;
    put(i, JSR(h));
    i->pc = 0x40;
    put(i, MOVEP_I(X_IPR));
    put(i, ipr);
    put(i, ANDI_MR(0xfc));
    put(i, JMP(i->pc));
}

static bool scsi_irqa_word(unsigned ipr, void (*transfer)(Board *b))
{
    Board b = board_start(" " S_DISK, false);
    Image img = { 0 };
    bool got;

    board_enable(&b);
    reset_dsps(&b);
    image_irqa(&img, ipr);
    dsp_load(&b, 0, &img);
    settle(&b);
    g_assert_cmphex(isr(&b, 0) & ISR_RXDF, ==, 0);
    transfer(&b);
    settle(&b);
    got = isr(&b, 0) & ISR_RXDF;
    if (got) {
        g_assert_cmphex(get_word(&b, 0), ==, 0xa1a1a1);
    }
    board_quit(&b);
    return got;
}

/* What the library leaves for the host to fetch after DSP 0's last pair. */
static void scsi_read_rest(Board *b)
{
    scsi_start_blocks(b, 0x28, 1, 384);
}

static void test_scsi_irqa(void)
{
    g_assert_true(scsi_irqa_word(0x01, scsi_read_block));
    g_assert_false(scsi_irqa_word(0x00, scsi_read_block));
    g_assert_false(scsi_irqa_word(0x01, scsi_inquiry));
    /* An interrupt here would start the next transfer's first pair early. */
    g_assert_false(scsi_irqa_word(0x01, scsi_read_rest));
}

/*
 * The controller ends a read once the rest of it fits in the FIFO. The
 * library waits for that before it has DSP 0 fetch the last words.
 */
static void test_scsi_read_tail(void)
{
    Board b = board_start("-global sgi-sonic-usp.dsp-thread=on " S_DISK, false);
    Image img = { 0 };

    board_enable(&b);
    reset_dsps(&b);
    put(&img, JMP(0x40));
    img.pc = 0x40;
    put_wait(&img, 0);
    for (unsigned int i = 0; i < 96; i++) {
        put(&img, MOVE_X(1, REG_A1, EA_ABS));
        put(&img, 0xc000);
    }
    put(&img, JMP(img.pc));
    dsp_load(&b, 0, &img);
    settle(&b);
    scsi_start_blocks(&b, 0x28, 3, 1024 + 192);
    g_assert_cmphex(sr(&b, S_STAT) & 0x80, ==, 0);
    send_word(&b, 0, 1);
    settle(&b);
    /* The board's thread does the rest, in its own time. */
    for (unsigned int i = 0; i < 6000 && !(sr(&b, S_STAT) & 0x80); i++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmphex(sr(&b, S_INTR), ==, S_INTR_BS);
    board_quit(&b);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/sgi-sonic-usp/identity", test_identity);
    qtest_add_func("/sgi-sonic-usp/bars", test_bars);
    qtest_add_func("/sgi-sonic-usp/control-block", test_control_block);
    qtest_add_func("/sgi-sonic-usp/control-block-unmodelled",
                   test_control_block_unmodelled);
    qtest_add_func("/sgi-sonic-usp/eeprom", test_eeprom);
    qtest_add_func("/sgi-sonic-usp/reset-control", test_reset_control);
    qtest_add_func("/sgi-sonic-usp/unmodelled-window", test_unmodelled_window);
    qtest_add_func("/sgi-sonic-usp/narrow-access", test_narrow_access);
    qtest_add_func("/sgi-sonic-usp/dsp/reset-values", test_dsp_reset_values);
    qtest_add_func("/sgi-sonic-usp/dsp/operating-mode",
                   test_dsp_operating_mode);
    qtest_add_func("/sgi-sonic-usp/dsp/bootstrap", test_bootstrap_runs_program);
    qtest_add_func("/sgi-sonic-usp/dsp/bootstrap-early-end",
                   test_bootstrap_early_end);
    qtest_add_func("/sgi-sonic-usp/dsp/host-poll", test_host_poll);
    qtest_add_func("/sgi-sonic-usp/dsp/command-after-word",
                   test_command_after_word);
    qtest_add_func("/sgi-sonic-usp/dsp/monitor", test_monitor);
    qtest_add_func("/sgi-sonic-usp/dsp/unknown-access",
                   test_dsp_unknown_access);
    qtest_add_func("/sgi-sonic-usp/dsp/phase1", test_phase1);
    qtest_add_func("/sgi-sonic-usp/dsp/interrupt", test_dsp_interrupt);
    qtest_add_func("/sgi-sonic-usp/dsp/trdy", test_dsp_trdy);
    qtest_add_func("/sgi-sonic-usp/dsp/init", test_dsp_init);
    qtest_add_func("/sgi-sonic-usp/dsp/pbc-reset", test_dsp_pbc_reset);
    qtest_add_func("/sgi-sonic-usp/dsp/dma-mode", test_dsp_dma_mode);
    qtest_add_func("/sgi-sonic-usp/dsp/rx-interrupt", test_dsp_rx_interrupt);
    qtest_add_func("/sgi-sonic-usp/dsp/tx-interrupt", test_dsp_tx_interrupt);
    qtest_add_func("/sgi-sonic-usp/dsp/host-priority", test_dsp_host_priority);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-status", test_dsp_ssi_status);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-interrupt", test_dsp_ssi_interrupt);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-tfs", test_dsp_ssi_tfs);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-tfs-wait", test_dsp_ssi_tfs_wait);
    qtest_add_func("/sgi-sonic-usp/dsp/sci-transmit", test_dsp_sci_transmit);
    qtest_add_func("/sgi-sonic-usp/dsp/timer", test_dsp_timer);
    qtest_add_func("/sgi-sonic-usp/dsp/timer-ts", test_dsp_timer_ts);
    qtest_add_func("/sgi-sonic-usp/dsp/wake", test_dsp_wake);
    qtest_add_func("/sgi-sonic-usp/dsp/wake-pulse", test_dsp_wake_pulse);
    qtest_add_func("/sgi-sonic-usp/ssi/tde-within-a-run",
                   test_ssi_tde_within_a_run);
    qtest_add_func("/sgi-sonic-usp/ssi/tde-interrupt-rate",
                   test_ssi_tde_interrupt_rate);
    qtest_add_func("/sgi-sonic-usp/dsp/wake-stale-status",
                   test_dsp_wake_stale_status);
    qtest_add_func("/sgi-sonic-usp/dsp/wake-stale-read",
                   test_dsp_wake_stale_read);
    qtest_add_func("/sgi-sonic-usp/dsp/call-ends-loop",
                   test_dsp_call_ends_loop);
    qtest_add_func("/sgi-sonic-usp/dsp/pin14", test_dsp_pin14);
    qtest_add_func("/sgi-sonic-usp/dsp/irqb-line", test_dsp_irqb_line);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-box", test_dsp_ssi_box);
    qtest_add_func("/sgi-sonic-usp/dsp/reset-instruction",
                   test_dsp_reset_instruction);
    qtest_add_func("/sgi-sonic-usp/dsp/command-vector-clash",
                   test_dsp_command_vector_clash);
    qtest_add_func("/sgi-sonic-usp/dsp/bcr-reset", test_dsp_bcr_reset);
    qtest_add_func("/sgi-sonic-usp/dsp/external-ram", test_dsp_external_ram);
    qtest_add_func("/sgi-sonic-usp/dsp/external-pram", test_dsp_external_pram);
    qtest_add_func("/sgi-sonic-usp/dsp/shared-spaces",
                   test_dsp_shared_spaces);
    qtest_add_func("/sgi-sonic-usp/dsp/frame-clock", test_dsp_frame_clock);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-tx-slots", test_dsp_ssi_tx_slots);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-words", test_dsp_ssi_words);
    qtest_add_func("/sgi-sonic-usp/dsp/ssi-rfs", test_dsp_ssi_rfs);
    qtest_add_func("/sgi-sonic-usp/dsp/pctl", test_dsp_pctl);
    qtest_add_func("/sgi-sonic-usp/dsp/sci", test_dsp_sci);
    qtest_add_func("/sgi-sonic-usp/dsp/address-bus", test_dsp_address_bus);
    qtest_add_func("/sgi-sonic-usp/dsp/shared-ram", test_dsp_shared_ram);
    qtest_add_func("/sgi-sonic-usp/dsp/dram-size", test_dsp_dram_size);
    qtest_add_func("/sgi-sonic-usp/dsp/dram-access", test_dsp_dram_access);
    qtest_add_func("/sgi-sonic-usp/dram-property", test_dram_property);
    qtest_add_func("/sgi-sonic-usp/scsi/registers", test_scsi_registers);
    qtest_add_func("/sgi-sonic-usp/scsi/self-test", test_scsi_self_test);
    qtest_add_func("/sgi-sonic-usp/scsi/interrupt", test_scsi_interrupt);
    qtest_add_func("/sgi-sonic-usp/scsi/bus", test_scsi_bus);
    qtest_add_func("/sgi-sonic-usp/scsi/status-by-transfer",
                   test_scsi_status_by_transfer);
    qtest_add_func("/sgi-sonic-usp/scsi/fifo", test_scsi_fifo);
    qtest_add_func("/sgi-sonic-usp/scsi/write-ahead", test_scsi_write_ahead);
    qtest_add_func("/sgi-sonic-usp/scsi/data-port", test_scsi_data_port);
    qtest_add_func("/sgi-sonic-usp/scsi/irqa", test_scsi_irqa);
    qtest_add_func("/sgi-sonic-usp/scsi/dram", test_scsi_dram);
    qtest_add_func("/sgi-sonic-usp/dsp/static-ram", test_dsp_static_ram);
    qtest_add_func("/sgi-sonic-usp/reset", test_reset);
    if (engine_is_jit()) {
        qtest_add_func("/sgi-sonic-usp/dsp/thread", test_dsp_thread);
        qtest_add_func("/sgi-sonic-usp/dsp/thread-command",
                       test_dsp_thread_command);
        qtest_add_func("/sgi-sonic-usp/dsp/thread-pulse",
                       test_dsp_thread_pulse);
        qtest_add_func("/sgi-sonic-usp/scsi/read-tail", test_scsi_read_tail);
    } else {
        qtest_add_func("/sgi-sonic-usp/migration", test_migration);
    }
    return g_test_run();
}
