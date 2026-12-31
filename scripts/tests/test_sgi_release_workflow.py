#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check release-workflow package pins without running a hosted build."""

import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
TEXT = (ROOT / '.github/workflows/release.yml').read_text()
WINDOWS = TEXT.split('\n  windows:\n', 1)[1].split('\n  windows-arm64:', 1)[0]
SETUP = WINDOWS.split('install: >-', 1)[1].split('\n      #', 1)[0]
PIN = WINDOWS.split('- name: pin Rust and bindgen', 1)[1].split('\n      - name:', 1)[0]


class WindowsPackageTests(unittest.TestCase):
    def test_setup_does_not_request_the_removed_bindgen_package(self):
        packages = SETUP.split()
        self.assertNotIn('mingw-w64-x86_64-rust-bindgen', packages)
        self.assertIn('mingw-w64-x86_64-rust', packages)
        self.assertIn('mingw-w64-x86_64-clang', packages)

    def test_pacman_installs_the_pinned_signed_bindgen_archive(self):
        url = ('https://repo.msys2.org/mingw/mingw64/'
               'mingw-w64-x86_64-rust-bindgen-0.73.2-1-any.pkg.tar.zst')
        self.assertIn('pacman -U --noconfirm', PIN)
        self.assertIn('"%s"' % url, PIN)


if __name__ == '__main__':
    unittest.main()
