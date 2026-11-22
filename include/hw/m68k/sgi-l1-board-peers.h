/*
 * The devices an Origin 3000 C-brick L1 board carries on its two-wire bus
 * and at chip select 3, beyond the identity EEPROMs.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef HW_M68K_SGI_L1_BOARD_PEERS_H
#define HW_M68K_SGI_L1_BOARD_PEERS_H

#include "hw/i2c/i2c.h"

/* The management USB controller's 64 KiB window, a sysbus device. */
#define TYPE_SGI_L1_USB_WINDOW "sgi-l1-usb-window"

/*
 * Fit the bus devices on @bus; @signals is driven. @pimm0 and @pimm1 are the
 * modules' codes (15 for none), @identity numbers their records, and the scan
 * chain is wired to @parallel_port.
 */
void sgi_l1_cbrick_peers_fit(I2CBus *bus, DeviceState *signals,
                             DeviceState *parallel_port, uint8_t pimm0,
                             uint8_t pimm1, unsigned identity);

/* Whether @code is a processor module code the firmware takes as present. */
bool sgi_l1_pimm_code_valid(uint8_t code);

/* The I-brick's expanders and monitors, all on the controller's own bus. */
void sgi_l1_ibrick_peers_fit(I2CBus *bus, DeviceState *parallel_port);

#endif
