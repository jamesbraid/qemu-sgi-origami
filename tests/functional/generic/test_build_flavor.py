#!/usr/bin/env python3
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
'''Check that a test run can name how its emulator was built'''

import json
import os

from qemu_test import QemuBaseTest, build_flavor


class BuildFlavor(QemuBaseTest):

    def binary_in(self, options):
        '''A fake emulator beside a meson record holding @options'''
        info = self.scratch_file('meson-info')
        os.makedirs(info, exist_ok=True)
        if options is not None:
            with open(os.path.join(info, 'intro-buildoptions.json'), 'w',
                      encoding='utf-8') as record:
                json.dump([{'name': name, 'value': value}
                           for name, value in options.items()], record)
        return self.scratch_file('qemu-system-fake')

    def test_optimised_build(self):
        binary = self.binary_in({'optimization': '2', 'debug_tcg': True})
        self.assertEqual(build_flavor(binary),
                         'optimization=2 debug_tcg=on')

    def test_unoptimised_build_is_flagged(self):
        binary = self.binary_in({'optimization': '0', 'debug_tcg': False})
        self.assertEqual(
            build_flavor(binary),
            'optimization=0 debug_tcg=off '
            '(unoptimised: not for timing measurements)')

    def test_record_without_optimization_is_reported_not_raised(self):
        binary = self.binary_in({'debug_tcg': True})
        self.assertIn('lacks optimization', build_flavor(binary))

    def test_missing_record_is_reported_not_raised(self):
        self.assertIn('build options unknown',
                      build_flavor(self.binary_in(None)))


if __name__ == '__main__':
    QemuBaseTest.main()
