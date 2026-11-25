#!/usr/bin/env python3
#
# Boots the stock Indigo (IP20) PROM to its menu and Command Monitor
#
# SPDX-License-Identifier: BSD-3-Clause
"""The stock PROM 4.0.5D on indigo-r4000 reaches its menu and Command Monitor,
on the serial console or on an Entry board's screen."""

import os

from qemu_test import QemuSystemTest
from qemu_test import exec_command
from qemu_test import exec_command_and_wait_for_pattern
from qemu_test import skipIfMissingEnv
from qemu_test import wait_for_console_pattern
from qemu_test.asset import LocalAsset

from lib_input import click_mouse, move_mouse, send_key
from lib_screen import (ColorVarietyCheck, DarkPixelFractionCheck,
                        LitPixelFractionCheck, RegionColorCheck,
                        ScreenCheckError, poll_screendump_until_checks_pass)

PROM_REL = 'firmware/ip20prom-4.0.5d/ip20prom.bin'
PROM_SHA256 = (
    'e6e1f1ed90d5979ef5829f823c2a4ff65ea24c3273a2b065a8b71abeba97f82f')


def scaled(seconds):
    """Stretch a wait by TIMEOUT_MULTIPLIER, which make applies to meson."""
    try:
        factor = float(os.environ.get('TIMEOUT_MULTIPLIER', 1))
        return seconds * max(1.0, factor)
    except ValueError:
        return seconds


class IndigoProm(QemuSystemTest):

    timeout = 240
    ASSET_PROM = LocalAsset(PROM_REL, PROM_SHA256)

    def launch(self, disk=None, extra=()):
        prom = self.ASSET_PROM.fetch()

        self.set_machine('indigo-r4000')
        self.vm.set_console()
        self.vm.add_args('-bios', str(prom), '-m', '32',
                         '-icount', 'shift=5,sleep=off', '-rtc', 'clock=vm',
                         *extra)
        if disk:
            self.vm.add_args('-drive', f'file={disk},format=raw,if=none,'
                             'id=d1', '-device',
                             'scsi-hd,bus=scsi.0,scsi-id=1,drive=d1')
        self.vm.launch()

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_blank_disk_reaches_the_command_monitor(self):
        disk = self.scratch_file('blank.img')
        with open(disk, 'wb') as image:
            image.truncate(64 * 1024 * 1024)
        self.launch(disk)

        wait_for_console_pattern(
            self, 'NVRAM checksum is incorrect: reinitializing the NVRAM.')
        wait_for_console_pattern(self, 'Running power-on diagnostics...')
        wait_for_console_pattern(self, 'System Maintenance Menu')
        exec_command_and_wait_for_pattern(
            self, '5', 'Command Monitor.  Type "exit" to return to the menu.')
        wait_for_console_pattern(self, '>>')
        exec_command_and_wait_for_pattern(self, 'hinv', 'System: IP20')
        wait_for_console_pattern(self, 'SCSI Disk: scsi(0)disk(1)')
        self.vm.shutdown()

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_empty_bus_waits_for_a_key(self):
        self.launch()

        wait_for_console_pattern(self, 'Running power-on diagnostics...')
        wait_for_console_pattern(self, 'SCSI device/cable diagnostic')
        wait_for_console_pattern(self, '[Press any key to continue.]')
        exec_command(self, '')
        wait_for_console_pattern(self, 'System Maintenance Menu')
        self.vm.shutdown()

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_entry_board_shows_the_menu(self):
        disk = self.scratch_file('blank.img')
        with open(disk, 'wb') as image:
            image.truncate(64 * 1024 * 1024)
        self.launch(disk, extra=('-device', 'sgi-lg1'))
        shot = self.scratch_file('entry.ppm')

        def reach(*checks):
            poll_screendump_until_checks_pass(
                self, self.vm, shot, checks, timeout_seconds=scaled(60))

        # The PROM's prompt: light text on the console window's grey.
        reach(ColorVarietyCheck('frame', (0, 0, 1024, 768), 100),
              LitPixelFractionCheck('prompt', (150, 203, 390, 20), 200, 0.05))
        # The menu's black labels on the shaded background. A key sent
        # while the PROM still starts up can be lost, so send it again.
        menu = DarkPixelFractionCheck('menu labels', (120, 90, 340, 330),
                                      48, 0.03)
        for _ in range(6):
            send_key(self.vm, 'ret')
            try:
                poll_screendump_until_checks_pass(
                    self, self.vm, shot, [menu], timeout_seconds=scaled(8))
                break
            except ScreenCheckError:
                pass
        reach(menu)
        # A relative mouse: clamp to the corner, then the PROM moves the
        # pointer two pixels for each unit, to the last entry's icon.
        move_mouse(self.vm, -2000, -2000, settle_seconds=scaled(0.1))
        move_mouse(self.vm, 45, 202, settle_seconds=scaled(0.1))
        click_mouse(self.vm, settle_seconds=scaled(0.2))
        reach(RegionColorCheck('monitor window', (150, 100, 700, 500),
                               (92, 92, 108), (100, 100, 116)))
        self.vm.shutdown()


if __name__ == '__main__':
    QemuSystemTest.main()
