/*
 * NEC uPD720101 function identities: the nec-ohci and nec-ehci host
 * controllers, three PCI functions of one slot, on the Bridge test head.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "libqos/pci-sgi-bridge.h"
#include "hw/pci/pci_regs.h"

#define MACHINE "-nodefaults -M none " QPCI_SGI_BRIDGE_HEAD
#define SLOT 4
#define CARD " -device nec-ohci,id=ohci0,addr=4.0,multifunction=on" \
             " -device nec-ohci,id=ohci1,addr=4.1" \
             " -device nec-ehci,id=ehci,addr=4.2"
/* The companions realize after the EHCI whose bus they name. */
#define COMPANION_CARD \
             " -device nec-ehci,id=ehci,addr=4.2" \
             " -device nec-ohci,id=ohci0,addr=4.0,multifunction=on," \
             "masterbus=ehci.0,firstport=0" \
             " -device nec-ohci,id=ohci1,addr=4.1," \
             "masterbus=ehci.0,firstport=2"

#define NEC_VENDOR_ID  0x1033
#define NEC_OHCI_ID    0x0035
#define NEC_EHCI_ID    0x00e0
/* Base class 0x0c, subclass 0x03, then the programming interface. */
#define OHCI_CLASS     0x0c0310
#define EHCI_CLASS     0x0c0320

#define OHCI_HC_CONTROL          0x04
#define OHCI_HC_INTERRUPT_ENABLE 0x10
#define OHCI_HC_RH_DESCRIPTOR_A  0x48
#define OHCI_OPERATIONAL         0x80
/* MIE, UE and SF: with no HCCA programmed the first frame ends in UE. */
#define OHCI_MIE_SF_UE           0x80000014
#define EHCI_HCSPARAMS           0x04
#define EHCI_USBSTS              0x24
#define EHCI_USBINTR             0x28
#define EHCI_USBINTR_PCD         0x04
/* Capability length 0x20 plus the port registers' offset 0x44, 4 bytes each. */
#define EHCI_PORTSC(n)           (0x64 + 4 * (n))
#define EHCI_PORTSC_PP           0x1000

#define BRIDGE_INT_STATUS        0x40000104

typedef struct Card {
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev[3];
    QPCIBar bar[3];
} Card;

static Card open_card_on(const char *card, const char *extra)
{
    Card c = { 0 };

    g_assert_true(qtest_has_device("nec-ohci"));
    g_assert_true(qtest_has_device("nec-ehci"));
    c.qts = qtest_initf(MACHINE "%s %s", card, extra);
    c.bus = qpci_init_sgi_bridge(c.qts, NULL);
    for (int f = 0; f < 3; f++) {
        c.dev[f] = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, f));
        g_assert_nonnull(c.dev[f]);
        qpci_device_enable(c.dev[f]);
        c.bar[f] = qpci_iomap(c.dev[f], 0, NULL);
    }
    return c;
}

static Card open_card(const char *extra)
{
    return open_card_on(CARD, extra);
}

static void close_card(Card *c)
{
    for (int f = 0; f < 3; f++) {
        g_free(c->dev[f]);
    }
    qpci_free_sgi_bridge(c->bus);
    qtest_quit(c->qts);
}

static uint32_t reg_read(Card *c, int f, unsigned offset)
{
    uint8_t b[4];

    qpci_memread(c->dev[f], c->bar[f], offset, b, sizeof(b));
    return ldl_le_p(b);
}

static void reg_write(Card *c, int f, unsigned offset, uint32_t value)
{
    uint8_t b[4];

    stl_le_p(b, value);
    qpci_memwrite(c->dev[f], c->bar[f], offset, b, sizeof(b));
}

static void test_identity(void)
{
    static const struct {
        unsigned device_id, class_code, revision, pin;
    } fn[3] = {
        { NEC_OHCI_ID, OHCI_CLASS, 0x43, 1 },
        { NEC_OHCI_ID, OHCI_CLASS, 0x43, 2 },
        { NEC_EHCI_ID, EHCI_CLASS, 0x04, 3 },
    };
    Card c = open_card("");

    for (int f = 0; f < 3; f++) {
        g_assert_cmphex(qpci_config_readw(c.dev[f], PCI_VENDOR_ID), ==,
                        NEC_VENDOR_ID);
        g_assert_cmphex(qpci_config_readw(c.dev[f], PCI_DEVICE_ID), ==,
                        fn[f].device_id);
        g_assert_cmphex(qpci_config_readl(c.dev[f], PCI_CLASS_REVISION) >> 8,
                        ==, fn[f].class_code);
        g_assert_cmphex(qpci_config_readb(c.dev[f], PCI_REVISION_ID), ==,
                        fn[f].revision);
        g_assert_cmphex(qpci_config_readw(c.dev[f], PCI_SUBSYSTEM_VENDOR_ID),
                        ==, NEC_VENDOR_ID);
        g_assert_cmphex(qpci_config_readw(c.dev[f], PCI_SUBSYSTEM_ID), ==,
                        fn[f].device_id);
        g_assert_cmphex(qpci_config_readb(c.dev[f], PCI_INTERRUPT_PIN), ==,
                        fn[f].pin);
        /* Min_Gnt and Max_Lat: 0x01 and 0x2a on OHCI, 0x10 and 0x22 on EHCI. */
        g_assert_cmphex(qpci_config_readb(c.dev[f], PCI_MIN_GNT), ==,
                        f == 2 ? 0x10 : 0x01);
        g_assert_cmphex(qpci_config_readb(c.dev[f], PCI_MAX_LAT), ==,
                        f == 2 ? 0x22 : 0x2a);
    }
    /* NumberDownstreamPorts, OpenHCI 1.0a section 7.4.1. */
    g_assert_cmpuint(reg_read(&c, 0, OHCI_HC_RH_DESCRIPTOR_A) & 0xff, ==, 2);
    g_assert_cmpuint(reg_read(&c, 1, OHCI_HC_RH_DESCRIPTOR_A) & 0xff, ==, 2);
    /* N_PORTS, EHCI 1.0 section 2.2.3. */
    g_assert_cmpuint(reg_read(&c, 2, EHCI_HCSPARAMS) & 0xf, ==, 4);
    /* PPC (bit 4) and the port routing rules bit (bit 7) are set. */
    g_assert_cmphex(reg_read(&c, 2, EHCI_HCSPARAMS) & 0x90, ==, 0x90);
    /* The port registers stop after the fourth port. */
    g_assert_cmphex(reg_read(&c, 2, EHCI_PORTSC(3)) & EHCI_PORTSC_PP, ==,
                    EHCI_PORTSC_PP);
    g_assert_cmphex(reg_read(&c, 2, EHCI_PORTSC(4)), ==, 0);
    close_card(&c);
}

/*
 * Slot 4's INTA and INTC reach input 4, INTB and INTD input 0: this tells INTB
 * from INTA and INTC from the parent's INTD, but not INTA from INTC.
 */
static unsigned int inputs(Card *c)
{
    return qtest_readl(c->qts, BRIDGE_INT_STATUS) & 0x11;
}

static void raise_interrupt(Card *c, int f)
{
    if (f == 2) {
        reg_write(c, f, EHCI_USBINTR, EHCI_USBINTR_PCD);
        /* A write to USBSTS re-evaluates the line. */
        reg_write(c, f, EHCI_USBSTS, 0);
    } else {
        reg_write(c, f, OHCI_HC_CONTROL, OHCI_OPERATIONAL);
        reg_write(c, f, OHCI_HC_INTERRUPT_ENABLE, OHCI_MIE_SF_UE);
        qtest_clock_step(c->qts, 3000000);
    }
}

static void test_delivery(void)
{
    const unsigned expect[3] = { 0x10, 0x01, 0x10 };

    for (int f = 0; f < 3; f++) {
        Card c = open_card(f == 2 ? "-device usb-kbd,bus=ehci.0" : "");

        g_assert_cmphex(inputs(&c), ==, 0);
        raise_interrupt(&c, f);
        g_assert_cmphex(inputs(&c), ==, expect[f]);
        close_card(&c);
    }
}

/* Reset clears the command and BAR registers, not the read-only pin. */
static void test_reset(void)
{
    const unsigned expect[3] = { 0x10, 0x01, 0x10 };

    for (int f = 0; f < 3; f++) {
        Card c = open_card(f == 2 ? "-device usb-kbd,bus=ehci.0" : "");

        qtest_system_reset(c.qts);
        for (int g = 0; g < 3; g++) {
            qpci_config_writel(c.dev[g], PCI_BASE_ADDRESS_0, c.bar[g].addr);
            qpci_device_enable(c.dev[g]);
            g_assert_cmphex(qpci_config_readb(c.dev[g], PCI_INTERRUPT_PIN), ==,
                            g + 1);
        }
        g_assert_cmphex(inputs(&c), ==, 0);
        raise_interrupt(&c, f);
        g_assert_cmphex(inputs(&c), ==, expect[f]);
        close_card(&c);
    }
}

/* The EHCI reports the two OHCI functions as companions of two ports each. */
static void test_companions(void)
{
    Card c = open_card_on(COMPANION_CARD, "");

    /* HCSPARAMS: N_CC in bits 15:12, N_PCC in 11:8 (EHCI 1.0, 2.2.3). */
    g_assert_cmphex((reg_read(&c, 2, EHCI_HCSPARAMS) >> 8) & 0xff, ==, 0x22);
    close_card(&c);
}

/* A third OHCI function is not a placement the chip has. */
static void test_ohci_function_two(void)
{
    g_autofree char *cmd = g_strdup_printf(
        "%s -display none -accel qtest -S " MACHINE
        " -device nec-ohci,id=a,addr=5.0,multifunction=on"
        " -device nec-ohci,id=b,addr=5.2",
        qtest_qemu_binary(NULL));
    g_autofree char *err = NULL;
    g_auto(GStrv) argv = NULL;
    int status;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL,
                               NULL, NULL, NULL, &err, &status, NULL));
    g_assert_true(WIFEXITED(status) && WEXITSTATUS(status) != 0);
    g_assert_nonnull(strstr(err, "nec-ohci is function 0 or 1"));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("nec-usb-hcd/identity", test_identity);
    qtest_add_func("nec-usb-hcd/delivery", test_delivery);
    qtest_add_func("nec-usb-hcd/reset", test_reset);
    qtest_add_func("nec-usb-hcd/companions", test_companions);
    qtest_add_func("nec-usb-hcd/ohci-function-two", test_ohci_function_two);
    return g_test_run();
}
