#!/usr/bin/env python3
#
# Types many setenv lines at the stock Visual Workstation PROM's monitor.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Write the PROM's environment flash sector many times.

VISWS_PROM names the 512 KiB PROM 1.1005 flash image; without it the test is
skipped and CI does not run it. Each setenv with a new value erases and
reprograms the sector, and the PROM prints "Error updating environment
variables in FLASH" when that fails. VISWS_SETENV_LINES sets the line count
(default 60) and VISWS_SETENV_MACHINE picks visws320 or visws540.
"""

import os
import re

from qemu_test import QemuSystemTest, skipIfMissingEnv

FLASH_ERROR = b'Error updating environment variables in FLASH'


class VisWSPromSetenv(QemuSystemTest):

    timeout = 900

    def _read_until(self, pattern):
        sock = self.vm.console_socket
        sock.settimeout(300)
        seen = b''
        while not re.search(pattern, seen):
            chunk = sock.recv(4096)
            if not chunk:
                self.fail(f'console closed waiting for {pattern!r}')
            seen += chunk
        return seen

    def _type(self, text, pattern):
        self.vm.console_socket.sendall(text.encode())
        return self._read_until(pattern)

    @skipIfMissingEnv('VISWS_PROM')
    def test_setenv_never_fails_to_write_flash(self):
        lines = int(os.environ.get('VISWS_SETENV_LINES', '60'))
        machine = os.environ.get('VISWS_SETENV_MACHINE', 'visws320')
        self.set_machine(machine)
        self.vm.set_console()
        self.vm.add_args('-smp', '1', '-nodefaults', '-no-reboot',
                         '-bios', os.environ['VISWS_PROM'],
                         '-device', 'usb-kbd,port=1',
                         '-device', 'usb-mouse,port=2')
        self.vm.launch()
        # Esc stops the boot, then option 5 is the command monitor.
        self._read_until(rb'esc key to continue')
        self._type('\x1b', rb'Press Esc key to stop|press any key to return')
        self._type('\x1b', rb'Option\?')
        self._type('5\r', rb'(320|540) =>')
        names = ('SystemPartition', 'OSLoadPartition', 'OSLoadFilename',
                 'OSLoader')
        failed = 0
        for i in range(lines):
            out = self._type(f'setenv {names[i % 4]} value{i}\r',
                             rb'(320|540) =>')
            failed += out.count(FLASH_ERROR)
        self.assertEqual(failed, 0,
                         f'{failed} of {lines} setenv lines failed to write '
                         'the flash')


if __name__ == '__main__':
    QemuSystemTest.main()
