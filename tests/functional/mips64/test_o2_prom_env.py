#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Seed an O2 PROM variable with qemu-sgi-machine-init and boot the PROM.

The stock PROM reads its environment from a checksummed record in the boot
flash. A state made with --prom-variable console=d must talk on the serial
line, and one made without it, whose record says console=g, must draw on the
graphics head with no banner on the serial line.
The PROM image is the 512 KiB O2 seed, supplied under
QEMU_TEST_SGI_ASSET_DIR.
"""

import json
import subprocess
import time
from pathlib import Path

from qemu_test import QemuBaseTest, skipIfMissingEnv
from qemu_test.asset import LocalAsset

PROM_REL = 'firmware/6.5.30/ip32prom.o2-seed.bin'
PROM_SHA256 = (
    '8c1898c1a2288f513b620bd4160831b7b1c7c5318b4ffd76be4c51aa5de61165')
STORES = ('node0-flash', 'node0-flash-state', 'nvram0', 'nvram0-clock')
BANNER = 'Starting up the system'


class O2PromEnv(QemuBaseTest):
    timeout = 240
    ASSET_PROM = LocalAsset(PROM_REL, PROM_SHA256)

    @staticmethod
    def qmp(qemu, command, **arguments):
        qemu.stdin.write(json.dumps({'execute': command,
                                     'arguments': arguments}) + '\n')
        qemu.stdin.flush()
        while True:
            reply = json.loads(qemu.stdout.readline())
            if 'return' in reply or 'error' in reply:
                return reply

    def serial_output(self, state, seconds, stop_at_banner, screendump=None):
        """Boot the PROM on the stores in state and return what the serial
        line printed, after seconds or at the banner; with screendump, also
        save the screen there."""
        flash = state / 'node0-flash.raw'
        machine = ('o2,' + ','.join(f'{s}={s}' for s in STORES) +
                   f',rom-image={flash},rom-size=524288,rom-offset=0,'
                   'rom-pad-byte=255,rom-at29c040a-protection=disabled,'
                   'rom-at29c040a-lower-lock=unlocked,'
                   'rom-at29c040a-upper-lock=unlocked,password-clear-input=0')
        argv = [self.qemu_bin, '-nodefaults', '-M', machine, '-m', '128',
                '-accel', 'tcg', '-display', 'none', '-monitor', 'none',
                '-nic', 'none', '-qmp', 'stdio']
        for store in STORES:
            argv += ['-blockdev', f'driver=raw,node-name={store},'
                     f'file.driver=file,file.filename={state}/{store}.raw']
        serial = state / 'serial.txt'
        argv += ['-serial', f'file:{serial}']
        with subprocess.Popen(argv, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, text=True) as qemu:
            end = time.monotonic() + seconds
            try:
                self.qmp(qemu, 'qmp_capabilities')
                while time.monotonic() < end and qemu.poll() is None:
                    if (stop_at_banner and serial.exists() and
                            BANNER in serial.read_text(errors='replace')):
                        break
                    time.sleep(0.5)
                if screendump:
                    self.assertIn('return', self.qmp(
                        qemu, 'screendump', filename=str(screendump)))
            finally:
                qemu.kill()
        return serial.read_text(errors='replace') if serial.exists() else ''

    def make_state(self, name, *variables):
        state = Path(self.workdir) / name
        tool = self.build_file('tools', 'sgi', 'qemu-sgi-machine-init')
        argv = [tool, '--machine', 'o2', '--boot-prom',
                str(self.ASSET_PROM.fetch())]
        for variable in variables:
            argv += ['--prom-variable', variable]
        subprocess.run([*argv, str(state)], check=True, timeout=60)
        return state

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_console_d_talks_on_serial(self):
        state = self.make_state('console-d', 'console=d')
        self.assertIn(BANNER, self.serial_output(state, 120, True))

    @skipIfMissingEnv('QEMU_TEST_SGI_ASSET_DIR')
    def test_default_is_silent_on_serial(self):
        state = self.make_state('console-g')
        shot = state / 'screen.ppm'
        text = self.serial_output(state, 40, False, shot)
        self.assertNotIn(BANNER, text)
        # A uniform screen means the PROM never drew on the graphics head.
        pixels = shot.read_bytes().split(b'\n', 3)[3]
        self.assertNotEqual(pixels, pixels[:3] * (len(pixels) // 3))


if __name__ == '__main__':
    QemuBaseTest.main()
