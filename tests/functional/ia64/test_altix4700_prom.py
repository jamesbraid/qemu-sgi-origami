#!/usr/bin/env python3
#
# Boots the stock SHub 2 PROM on the Altix 4700 to the EFI shell.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot the stock SHub 2 PROM on the Altix 4700 to the EFI shell.

ALTIX4700_PROM names the PROM image (snprom 10.54, 12 MiB). Without it the
test is skipped, and the image is never part of the tree, so CI does not run
it. The page docs/system/ia64/altix4700.rst records what the PROM prints.
"""

import os

from qemu_test import (QemuSystemTest, skipIfMissingEnv,
                       wait_for_console_pattern)


class Altix4700Prom(QemuSystemTest):

    timeout = 300

    @skipIfMissingEnv('ALTIX4700_PROM')
    def test_prom_reaches_the_efi_shell(self):
        self.set_machine('altix4700')
        log = self.log_file('qemu.log')
        self.vm.set_machine('altix4700,topology=altix4700-iru,nodes=1')
        self.vm.set_console()
        self.vm.add_args('-m', '2G', '-bios', os.environ['ALTIX4700_PROM'],
                         '-display', 'none', '-no-reboot',
                         '-d', 'unimp,guest_errors', '-D', log,
                         '-trace', 'sgi_l1_sn2_display')
        self.vm.launch()
        wait_for_console_pattern(self, '2 CPUs on 2 nodes found.',
                                 'system boot halted')
        # Both PCI-X buses of the base I/O blade.
        wait_for_console_pattern(self, 'corelet0:bus0')
        wait_for_console_pattern(self, 'corelet1:bus0')
        wait_for_console_pattern(self, 'Shell>')
        with open(log, errors='replace') as text:
            text = text.read()
        self.assertIn('Prom starting...', text)
        self.assertNotIn('sgi-shub2: unsupported', text)


if __name__ == '__main__':
    QemuSystemTest.main()
