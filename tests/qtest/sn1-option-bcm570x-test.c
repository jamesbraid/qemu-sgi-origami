/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * A BCM570x in Origin 300 head E device 1, word swap set, given a 64-bit
 * address high half first: a doubleword store (Tigon driver), two words (tg3).
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-test.h"

#define HEAD_E          (SPACE_IO + (UINT64_C(0xe) << 24))
#define HEAD_E_DEVICE1  (HEAD_E + 0x400000)
#define BEDROCK_LOCAL   (SPACE_IO + UINT64_C(0x01000000))
#define MD_MEMORY_CONFIG 0x780008
#define MD_INSTALLED_PAIR0 UINT64_C(0x33)
#define ADAPTER_MMIO    0x10000000
#define PCI_MISC_CTL    0x68
#define MISC_CTL_WORDSWAP 0x8

/* A direct64 address: target widget 0xa in bits 63:60, swap bit 55 set. */
#define DMA_PREFIX      UINT64_C(0xa080000000000000)
#define STATUS_PHYS     0x00800000

#define BCM_MBX_TX_PROD_LO      0x0304
#define BCM_RX_MODE             0x0468
#define BCM_MODE_CTL            0x6800
#define BCM_DMA_SWAP_OPTIONS    0x36
#define BCM_HCC_MODE            0x3c00
#define BCM_HCC_STATUSBLK_HI    0x3c38
#define BCM_HCC_STATUSBLK_LO    0x3c3c
#define BCM_SRAM_WINDOW         0x8000
#define BCM_SRAM_SEND_RING_RCB  0x0100
#define BCM_ENABLE              0x2
#define BCM_STATFLAG_UPDATED    0x1

static void test_status_block_address(const void *doubleword)
{
    g_autofree char *prom = NULL, *log = NULL, *log_text = NULL;
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    uint64_t config = HEAD_E + 0x20000 + 0x1000;
    uint8_t block[4];
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn1-option-bcm570x-prom-XXXXXX", &prom, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    fd = g_file_open_tmp("sn1-option-bcm570x-log-XXXXXX", &log, &error);
    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);

    qts = qtest_initf("-M origin300 -cpu R14000 -smp 2 -bios %s "
                      "-nodefaults -display none -d guest_errors -D %s "
                      "-device bcm570x,bus=head-e.0,addr=1", prom, log);
    qtest_writeq(qts, BEDROCK_LOCAL + MD_MEMORY_CONFIG, MD_INSTALLED_PAIR0);
    qtest_writel(qts, config + PCI_BAR0, ADAPTER_MMIO);
    qtest_writel(qts, config + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, HEAD_E + 0x204 + 8,
                 DEV_MEMORY_SPACE | (ADAPTER_MMIO >> 20));
    qtest_writel(qts, config + PCI_MISC_CTL,
                 qtest_readl(qts, config + PCI_MISC_CTL) | MISC_CTL_WORDSWAP);
    qtest_writel(qts, HEAD_E_DEVICE1 + BCM_MODE_CTL, BCM_DMA_SWAP_OPTIONS);

    /* Send ring length, so the producer write below is in range. */
    qtest_writel(qts, HEAD_E_DEVICE1 + BCM_SRAM_WINDOW +
                 BCM_SRAM_SEND_RING_RCB + 8, 8 << 16);
    if (doubleword) {
        qtest_writeq(qts, HEAD_E_DEVICE1 + BCM_HCC_STATUSBLK_HI,
                     DMA_PREFIX | STATUS_PHYS);
    } else {
        qtest_writel(qts, HEAD_E_DEVICE1 + BCM_HCC_STATUSBLK_HI,
                     DMA_PREFIX >> 32);
        qtest_writel(qts, HEAD_E_DEVICE1 + BCM_HCC_STATUSBLK_LO, STATUS_PHYS);
    }
    g_assert_cmphex(qtest_readl(qts, HEAD_E_DEVICE1 + BCM_HCC_STATUSBLK_HI),
                    ==, DMA_PREFIX >> 32);
    g_assert_cmphex(qtest_readl(qts, HEAD_E_DEVICE1 + BCM_HCC_STATUSBLK_LO),
                    ==, STATUS_PHYS);

    qtest_memset(qts, STATUS_PHYS, 0, sizeof(block));
    qtest_writel(qts, HEAD_E_DEVICE1 + BCM_HCC_MODE, BCM_ENABLE);
    qtest_writel(qts, HEAD_E_DEVICE1 + BCM_RX_MODE, BCM_ENABLE);
    qtest_writel(qts, HEAD_E_DEVICE1 + BCM_MBX_TX_PROD_LO, 0);

    qtest_memread(qts, STATUS_PHYS, block, sizeof(block));
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &log_text, NULL, &error));
    g_assert_null(strstr(log_text, "unsupported DMA address"));
    /* The block's first word, big-endian, carries the updated flag. */
    g_assert_cmphex(ldl_be_p(block), ==, BCM_STATFLAG_UPDATED);
    unlink(prom);
    unlink(log);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("/sn1/option-bcm570x/status-block-doubleword-address",
                        GINT_TO_POINTER(true), test_status_block_address);
    qtest_add_data_func("/sn1/option-bcm570x/status-block-two-word-address",
                        GINT_TO_POINTER(false), test_status_block_address);
    return g_test_run();
}
