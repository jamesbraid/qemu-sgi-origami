#!/usr/bin/env python3
#
# Runs the stock SHub 1 PROM on the Prism and records how far discovery gets.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the stock SHub 1 PROM (snprom 10.54) on the Prism.

The image is QEMU_TEST_SGI_ASSET_DIR/firmware/snprom-10.54/shub1snprom.bin, or
the file PRISM_PROM names; the test skips, naming the path, when neither exists.
It asserts the SAL banner and the start of discovery; the runs it follows are
in docs/system/ia64/prism.rst.
"""

import os
import re
import subprocess
import time

from qemu_test import QemuSystemTest

FOUND = re.compile(r'Found (\d+) objects \((\d+) chipsets, (\d+) routers, '
                   r'(\d+) iochipsets\)')
# What the TIOCA attach prints when it refuses. Logged only: no run has reached
# the attach, so their absence proves nothing yet.
REFUSALS = ('ignoring board type', 'Ignoring probe of rev 1 CA bus')
# Why the TIO would have no board.
NOTES = ('No TIO lboard', 'Unable to find host')
DISCOVERY = 'Discovering NUMAlink connectivity'
UNSUPPORTED = re.compile(r'sgi-\S+: unsupported .*')

PROM_REL = os.path.join('firmware', 'snprom-10.54', 'shub1snprom.bin')
FOUND_SECONDS = 400
WATCH_SECONDS = 60


class PrismProm(QemuSystemTest):

    timeout = 540

    def read(self, path):
        with open(path, errors='replace') as f:
            return f.read()

    def resolve_prom(self):
        root = os.environ.get('QEMU_TEST_SGI_ASSET_DIR')
        path = os.environ.get('PRISM_PROM') or (
            os.path.join(root, PROM_REL) if root else PROM_REL)
        if not os.path.isfile(path):
            self.skipTest(f'no PROM image at {path}: set PRISM_PROM or '
                          'QEMU_TEST_SGI_ASSET_DIR')
        return path

    def report_stop(self, text, log):
        # Before any assertion: where the PROM stopped, if it did.
        tail = (self.read(log).strip().splitlines()[-5:]
                if os.path.exists(log) else [])
        self.log.info('VM running: %s', self.vm.is_running())
        self.log.info('last console line: %s',
                      text.strip().splitlines()[-1] if text.strip() else None)
        self.log.info('last log lines: %s', tail)

    def make_flash_stores(self, prom):
        state = self.scratch_file('flash')
        tool = self.build_file('tools', 'sgi', 'qemu-sgi-machine-init')
        if not os.path.exists(tool):
            self.skipTest('qemu-sgi-machine-init is not built')
        done = subprocess.run(
            [tool, '--machine', 'altix350,topology=altix350-ring,nodes=2',
             '--boot-prom', prom, state],
            capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        return [os.path.join(state, f'node{i}-flash.raw') for i in range(2)]

    def test_prom_discovery(self):
        self.set_machine('prism')
        flash = self.make_flash_stores(self.resolve_prom())
        console = self.log_file('console.txt')
        log = self.log_file('qemu.log')
        self.vm.set_machine('prism,l1-type-code.0=,l1-type-code.1=108,'
                            'node0-flash=f0,node1-flash=f1')
        for i, path in enumerate(flash):
            self.vm.add_args(
                '-blockdev', f'driver=file,filename={path},node-name=f{i}')
        self.vm.add_args('-m', '4G', '-display', 'none', '-no-reboot',
                         '-chardev', f'file,id=l1,path={console}',
                         '-serial', 'chardev:l1',
                         '-serial', 'null',
                         '-d', 'unimp,guest_errors', '-D', log)
        self.vm.launch()
        deadline = time.monotonic() + FOUND_SECONDS
        text = ''
        while time.monotonic() < deadline:
            text = self.read(console) if os.path.exists(console) else ''
            if DISCOVERY in text or not self.vm.is_running():
                break
            time.sleep(2)
        self.report_stop(text, log)
        self.assertIn('SGI SAL Version 5.04', text)
        self.assertIn(DISCOVERY, text)
        if self.vm.is_running():
            time.sleep(WATCH_SECONDS)
        text = self.read(console)
        unsupported = UNSUPPORTED.findall(self.read(log))
        for note in REFUSALS + NOTES:
            self.log.info('%r printed: %s', note, note in text)
        found = FOUND.findall(text)
        self.log.info('objects: %s', found[-1] if found else None)
        self.log.info('Shell> reached: %s', 'Shell>' in text)
        self.log.info('last console line after the watch: %s',
                      text.strip().splitlines()[-1] if text.strip() else None)
        self.log.info('first unsupported access: %s',
                      unsupported[0] if unsupported else None)


if __name__ == '__main__':
    QemuSystemTest.main()
