#!/usr/bin/env python3
#
# Runs the stock SHub 1 PROM on the Prism and records how far discovery gets.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the stock SHub 1 PROM (snprom 10.54) on the Prism.

The image is QEMU_TEST_SGI_ASSET_DIR/firmware/snprom-10.54/shub1snprom.bin, or
the file PRISM_PROM names; the test skips, naming the path, when neither exists.
It asserts the SAL banner and the start of discovery, and, with the graphics
pipe (fitted with a -device, since the harness passes -vga none), that the
PROM selects it as the kernel's VGA console and the EFI shell's prompt is in
the card's text buffer, for the R420 (the slot's default) and the R350, and
that it finds a pipe on each of the two TIOs; the runs it follows are in
docs/system/ia64/prism.rst.
"""

import os
import re
import subprocess
import time

from qemu_test import QemuSystemTest

FOUND = re.compile(r'Found (\d+) objects \((\d+) chipsets, (\d+) routers, '
                   r'(\d+) iochipsets\)')
# The two nodes and the graphics brick's two TIOs.
OBJECTS = ('4', '2', '0', '2')
# What the TIOCA attach prints when it refuses.
REFUSALS = ('ignoring board type', 'Ignoring probe of rev 1 CA bus')
# Why the TIO would have no board.
NOTES = ('No TIO lboard', 'Unable to find host')
DISCOVERY = 'Discovering NUMAlink connectivity'
UNSUPPORTED = re.compile(r'sgi-\S+: unsupported .*')
# What the PROM prints when it finds the pipe on the TIOCA's bus. The segment is
# a real Prism's for the first TIO. The first form is SAL 5.04's, the second
# SAL 4.56's.
VGA_CONSOLE = re.compile(r'Default Kernel VGA console device selected: '
                         r'\[0017:00:00\.00\]|Picked segment 23 bus 0')
# A graphics bus as the PROM lists it: the segment and the TIO's slab.
AGP_BUS = re.compile(r'GAbrick.*:slab(\d):corelet2:agp')

PROM_REL = os.path.join('firmware', 'snprom-10.54', 'shub1snprom.bin')
FOUND_SECONDS = 400
WATCH_SECONDS = 60
# The PROM numbers the XG2N's TIO 1; the TIOCA is on its corelet 2, and the
# VGA text window is 0xb8000 into the TIOCA's legacy window at +0x8000000.
TEXT_WINDOW = (1 << 38) + (2 << 28) + 0x8000000 + 0xb8000
TEXT_ROWS, TEXT_COLUMNS = 25, 80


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
            [tool, '--machine', 'altix350,nodes=2',
             '--boot-prom', prom, state],
            capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        return [os.path.join(state, f'node{i}-flash.raw') for i in range(2)]

    def launch(self, buses=('tioca-pci',), product='x3'):
        self.set_machine('prism')
        flash = self.make_flash_stores(self.resolve_prom())
        console = self.log_file('console.txt')
        log = self.log_file('qemu.log')
        self.vm.set_machine('prism,node0-flash=f0,node1-flash=f1')
        # The harness passes -vga none, which skips the default pipe.
        for bus in buses:
            self.vm.add_args('-device', f'ati-r300,bus={bus},addr=0,'
                             f'product={product}')
        for i, path in enumerate(flash):
            self.vm.add_args(
                '-blockdev', f'driver=file,filename={path},node-name=f{i}')
        self.vm.add_args('-m', '4G', '-display', 'none', '-no-reboot',
                         '-chardev', f'file,id=l1,path={console}',
                         '-serial', 'chardev:l1',
                         '-serial', 'null',
                         '-d', 'unimp,guest_errors', '-D', log)
        self.vm.launch()
        return console, log

    def test_prom_discovery(self):
        console, log = self.launch(buses=())
        deadline = time.monotonic() + FOUND_SECONDS
        text = ''
        while time.monotonic() < deadline:
            text = self.read(console) if os.path.exists(console) else ''
            if DISCOVERY in text or not self.vm.is_running():
                break
            time.sleep(2)
        self.report_stop(text, log)
        self.assertIn('SGI SAL Version ', text)
        self.assertIn(DISCOVERY, text)
        if self.vm.is_running():
            time.sleep(WATCH_SECONDS)
        text = self.read(console)
        unsupported = UNSUPPORTED.findall(self.read(log))
        for note in REFUSALS + NOTES:
            self.log.info('%r printed: %s', note, note in text)
        found = FOUND.findall(text)
        self.log.info('objects: %s', found[-1] if found else None)
        if found:
            self.assertEqual(found[-1], OBJECTS)
        self.log.info('Shell> reached: %s', 'Shell>' in text)
        self.log.info('last console line after the watch: %s',
                      text.strip().splitlines()[-1] if text.strip() else None)
        self.log.info('first unsupported access: %s',
                      unsupported[0] if unsupported else None)

    def card_text(self):
        # The 80x25 characters of the card's colour text buffer, one row each.
        dump = self.scratch_file('screen.bin')
        self.vm.cmd('memsave', {'val': TEXT_WINDOW, 'cpu-index': 0,
                                'size': 2 * TEXT_ROWS * TEXT_COLUMNS,
                                'filename': dump})
        with open(dump, 'rb') as f:
            cells = f.read()[0::2]
        text = ''.join(chr(c) if 32 <= c < 127 else ' ' for c in cells)
        return [text[r * TEXT_COLUMNS:(r + 1) * TEXT_COLUMNS].rstrip()
                for r in range(TEXT_ROWS)]

    def shell_on_card_text_window(self, product, buses=('tioca-pci',)):
        console, log = self.launch(buses, product)
        deadline = time.monotonic() + FOUND_SECONDS
        text = ''
        while time.monotonic() < deadline and 'Shell>' not in text:
            text = self.read(console) if os.path.exists(console) else ''
            time.sleep(2)
        self.report_stop(text, log)
        self.assertIn('Shell>', text)
        self.assertRegex(text, VGA_CONSOLE)
        self.assertIn(OBJECTS, FOUND.findall(text))
        # Both buses are listed, with a card or without.
        self.assertEqual(sorted(AGP_BUS.findall(text)), ['1', '2'])
        # The console prints to both outputs; give the card a moment.
        end = time.monotonic() + 30
        rows = self.card_text()
        while 'Shell>' not in rows and time.monotonic() < end:
            time.sleep(1)
            rows = self.card_text()
        self.log.info('card text window:\n%s', '\n'.join(rows))
        self.assertIn('Shell>', rows)

    def test_shell_on_card_text_window(self):
        # The slot's default: function 1 has a 128 MiB BAR the PROM places.
        self.shell_on_card_text_window('x3')

    def test_shell_with_two_pipes(self):
        # The console is the first TIO's card; the second is only listed.
        self.shell_on_card_text_window('x3', ('tioca-pci', 'tioca1-pci'))

    def test_shell_on_r350_card_text_window(self):
        self.shell_on_card_text_window('x2')


if __name__ == '__main__':
    QemuSystemTest.main()
