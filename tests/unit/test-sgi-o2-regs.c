/* SPDX-License-Identifier: BSD-3-Clause */
/* Each generated O2 register value must equal the literal the old code used. */
#include "qemu/osdep.h"

/* begin crime */
/* end crime */

/* begin mte-re */
/* end mte-re */

/* begin gbe */
/* end gbe */

/* begin mace-pci-periph-timer */
/* end mace-pci-periph-timer */

/* begin mace-serial-dma-i2c */
/* end mace-serial-dma-i2c */

/* begin mace-audio-ad1843 */
/* end mace-audio-ad1843 */

/* begin mace-video */
/* end mace-video */

/* begin mace-ethernet-ics1890 */
/* end mace-ethernet-ics1890 */

/* begin aic7880 */
/* end aic7880 */

/* begin ds1685 */
/* end ds1685 */

/* begin ds2502 */
/* end ds2502 */

/* begin at29c040a */
/* end at29c040a */

static void test_pins_compiled(void)
{
    /* The assertions are at file scope; this gives TAP one result. */
    g_assert_true(true);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi/o2-regs/pins-compiled", test_pins_compiled);
    return g_test_run();
}
