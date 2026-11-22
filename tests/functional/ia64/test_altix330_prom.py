#!/usr/bin/env python3
#
# Boots the stock PROM on the Altix 330 to its EFI shell.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the stock PROM on the Altix 330 to its EFI shell.

ALTIX330_PROM names the PROM image. Without it the test is skipped, and the
image is never part of the tree, so CI does not run it. None of the board's
base I/O parts is modelled; the PROM finds both PIC buses empty and goes on.
"""

import os

from qemu_test import QemuSystemTest, skipIfMissingEnv
from qemu_test import wait_for_console_pattern


class Altix330Prom(QemuSystemTest):

    timeout = 540

    @skipIfMissingEnv('ALTIX330_PROM')
    def test_prom_reaches_the_efi_shell(self):
        self.set_machine('altix330')
        self.vm.set_console()
        self.vm.add_args('-m', '2G', '-bios', os.environ['ALTIX330_PROM'],
                         '-display', 'none', '-no-reboot')
        self.vm.launch()
        wait_for_console_pattern(self, 'SGI SAL Version 5.04')
        wait_for_console_pattern(self, 'Switching to RAM and testing CPU')
        wait_for_console_pattern(self, 'DONE', 'FAILED')
        wait_for_console_pattern(self, 'Found 1 objects (1 chipsets, 0 routers')
        wait_for_console_pattern(self, 'Shell>')


if __name__ == '__main__':
    QemuSystemTest.main()
