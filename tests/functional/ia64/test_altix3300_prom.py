#!/usr/bin/env python3
#
# Boots the stock PROM on a two-node Altix 3300 to its EFI shell.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the stock PROM on the Altix 3300 (two C-brick nodes, one IX-brick).

ALTIX3300_PROM names the PROM image (the Altix 350's snprom 10.54). Without
it the test is skipped, and the image is never part of the tree, so CI does
not run it. Each node runs the PROM from its own flash, which
qemu-sgi-machine-init makes, and the model's multi-link L1 stays outside
console mode until it is sent Ctrl-D, so the test sends it before the first
instruction runs.
"""

import os
import subprocess

from qemu_test import QemuSystemTest, skipIfMissingEnv
from qemu_test import wait_for_console_pattern

MACHINE = 'altix3000,topology=altix3300,nodes=2'


class Altix3300Prom(QemuSystemTest):

    timeout = 540

    @skipIfMissingEnv('ALTIX3300_PROM')
    def test_prom_reaches_the_efi_shell(self):
        self.set_machine('altix3000')
        init = self.build_file('tools', 'sgi', 'qemu-sgi-machine-init')
        flash = self.scratch_file('flash')
        subprocess.run([init, '-M', MACHINE,
                        '--boot-prom', os.environ['ALTIX3300_PROM'], flash],
                       check=True, timeout=60)
        self.vm.set_machine(MACHINE + ',node0-flash=node0-flash,'
                            'node1-flash=node1-flash')
        self.vm.set_console()
        self.vm.add_args('-cpu', 'madison-1600-3m', '-smp', '4', '-m', '4096',
                         '-display', 'none', '-no-reboot', '-S')
        for node in ('node0', 'node1'):
            self.vm.add_args('-blockdev',
                             f'driver=raw,node-name={node}-flash,'
                             'file.driver=file,file.filename='
                             f'{flash}/{node}-flash.raw')
        self.vm.launch()
        self.vm.console_socket.sendall(b'\x04')
        self.vm.cmd('cont')
        wait_for_console_pattern(self, 'SGI SAL Version 5.04')
        wait_for_console_pattern(self, 'Found 2 objects (2 chipsets, 0 routers')
        wait_for_console_pattern(self, '4 CPUs on 2 nodes found.')
        wait_for_console_pattern(self, 'Altix IO Topology Information')
        wait_for_console_pattern(self, 'Shell>')


if __name__ == '__main__':
    QemuSystemTest.main()
