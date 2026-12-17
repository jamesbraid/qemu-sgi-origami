#!/usr/bin/env python3
#
# Boots the stock R3000 Indigo (IP12) PROM far enough to read its audio probe
#
# SPDX-License-Identifier: BSD-3-Clause
"""The stock PROM runs its DSP program on the audio block of indigo with
-cpu R3000A, and the Command Monitor's hinv prints the gate array revision:
3, or 10 with aud1=on."""

from qemu_test import QemuSystemTest
from qemu_test import exec_command
from qemu_test import exec_command_and_wait_for_pattern
from qemu_test import skipIfMissingEnv
from qemu_test import wait_for_console_pattern
from qemu_test.asset import LocalAsset

PROM_REL = 'firmware/ip12prom-4.0.1c/ip12prom.bin'
PROM_SHA256 = (
    '00b9565112db09e5d5d8a9592152bdf5bd9207dcc1986dc807e0d3b802754c01')


class IndigoR3000Prom(QemuSystemTest):

    timeout = 240
    ASSET_PROM = LocalAsset(PROM_REL, PROM_SHA256)

    def hinv_prints(self, revision, machine_options=()):
        self.set_machine('indigo')
        self.vm.set_console()
        self.vm.add_args('-cpu', 'R3000A',
                         '-bios', str(self.ASSET_PROM.fetch()), '-m', '32',
                         '-icount', 'shift=5,sleep=off', '-rtc', 'clock=vm',
                         *machine_options)
        self.vm.launch()

        # With no disk the diagnostics fail and wait for a key.
        wait_for_console_pattern(self, '[Press any key to continue.]')
        exec_command(self, '')
        wait_for_console_pattern(self, 'System Maintenance Menu')
        exec_command_and_wait_for_pattern(
            self, '5', 'Command Monitor.  Type "exit" to return to the menu.')
        wait_for_console_pattern(self, '>>')
        exec_command_and_wait_for_pattern(
            self, 'hinv', f'Audio processor, revision {revision}')
        self.vm.shutdown()

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_hal1_is_revision_3(self):
        self.hinv_prints(3)

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_aud1_is_revision_10(self):
        self.hinv_prints(10, ('-machine', 'aud1=on'))


if __name__ == '__main__':
    QemuSystemTest.main()
