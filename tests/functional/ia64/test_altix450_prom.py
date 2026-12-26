#!/usr/bin/env python3
#
# Boots the stock SHub 2 PROM on the Altix 450 to the EFI shell.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot the stock SHub 2 PROM on the Altix 450 to the EFI shell.

ALTIX4700_PROM names the PROM image (snprom 10.54, 12 MiB). Without it the
test is skipped, and the image is never part of the tree, so CI does not run
it. The page docs/system/ia64/altix450.rst records what the PROM prints.
"""

import os

from qemu_test import (QemuSystemTest, skipIfMissingEnv,
                       wait_for_console_pattern)


class Altix450Prom(QemuSystemTest):

    timeout = 600

    @skipIfMissingEnv('ALTIX4700_PROM')
    def test_four_blades_reach_the_efi_shell(self):
        self.set_machine('altix450')
        log = self.log_file('qemu.log')
        self.vm.set_console()
        self.vm.add_args('-m', '8G', '-bios', os.environ['ALTIX4700_PROM'],
                         '-display', 'none', '-no-reboot',
                         '-d', 'unimp,guest_errors', '-D', log)
        self.vm.launch()
        wait_for_console_pattern(self, '8 CPUs on 5 nodes found.',
                                 'system boot halted')
        # A node whose clock does not follow the first one's loses its CPUs.
        wait_for_console_pattern(self, 'corelet1:bus0',
                                 'Temporarily disabling')
        wait_for_console_pattern(self, 'Shell>')
        with open(log, errors='replace') as text:
            self.assertNotIn('sgi-shub2: unsupported', text.read())


if __name__ == '__main__':
    QemuSystemTest.main()
