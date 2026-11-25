#!/usr/bin/env python3
#
# Runs the stock SHub 2 PROM on the Altix 4700 to its first console request.
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the stock SHub 2 PROM on the Altix 4700 until it asks for the console.

ALTIX4700_PROM names the PROM image (snprom 10.54, 12 MiB). Without it the
test is skipped, and the image is never part of the tree, so CI does not run
it. The test asserts that the L1 is sent the request that displays "Prom
starting...", which needs the SHub 2's word link to deliver a whole frame. It
then lets the PROM run on and records where it stopped: the last progress
code, the last console text and the first access the model does not support.
It does not assert the EFI shell: the model goes no further than the first
stop, and a stop is a finding, not a failure.

No run has happened yet. Its stop will be recorded in the page
docs/system/ia64/altix4700.rst.
"""

import os
import re
import time

from qemu_test import QemuSystemTest, skipIfMissingEnv

# The L1 trace event's text and the models' progress and refusal log lines.
DISPLAY = re.compile(r'sgi_l1_sn2_display text=(.*)')
PROGRESS = re.compile(
    r'sgi-shub2: progress at (0x[0-9a-f]+) value (0x[0-9a-f]+)')
UNSUPPORTED = re.compile(r'sgi-\S+: unsupported .*')

# The first request is sent within seconds; the rest is how long to watch.
FIRST_REQUEST_SECONDS = 240
WATCH_SECONDS = 120


class Altix4700Prom(QemuSystemTest):

    timeout = 540

    def read_log(self, path):
        with open(path, errors='replace') as log:
            return log.read()

    @skipIfMissingEnv('ALTIX4700_PROM')
    def test_prom_reaches_its_first_console_request(self):
        self.set_machine('altix4700')
        log = self.log_file('qemu.log')
        self.vm.set_machine('altix4700,topology=altix4700-iru,nodes=1')
        self.vm.set_console()
        self.vm.add_args('-m', '2G', '-bios', os.environ['ALTIX4700_PROM'],
                         '-display', 'none', '-no-reboot',
                         '-d', 'unimp,guest_errors', '-D', log,
                         '-trace', 'sgi_l1_sn2_display')
        self.vm.launch()
        start = time.monotonic()
        deadline = start + FIRST_REQUEST_SECONDS
        text = ''
        while time.monotonic() < deadline:
            text = self.read_log(log) if os.path.exists(log) else ''
            if 'Prom starting...' in text:
                break
            time.sleep(2)
        self.assertIn('Prom starting...', text,
                      'the PROM never sent its first console request')
        seen = time.monotonic() - start
        time.sleep(WATCH_SECONDS)
        text = self.read_log(log)
        shown = DISPLAY.findall(text)
        progress = PROGRESS.findall(text)
        unsupported = UNSUPPORTED.findall(text)
        self.log.info('first console request after %.0f s', seen)
        self.log.info('last L1 text: %s', shown[-1] if shown else None)
        self.log.info('last progress code: %s', progress[-1] if progress
                      else None)
        self.log.info('progress ports used: %s',
                      sorted({port for port, _ in progress}))
        self.log.info('first unsupported access: %s',
                      unsupported[0] if unsupported else None)


if __name__ == '__main__':
    QemuSystemTest.main()
