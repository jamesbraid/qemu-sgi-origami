#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Run the source-built MIPS CPU ROM matrix through native QEMU tests."""

import concurrent.futures
import os
from pathlib import Path
import subprocess
import sys

from qemu_test import QemuSystemTest
from qemu_test.config import BUILD_DIR
from lib_sgi_roms import CONFIGS, read_suite


CONFIG_ARGS = {
    'default': [],
    '4cpu-2node': ['-M', 'topology=origin200-dual', '-m', '128',
                  '-smp', '4', '-accel', 'tcg,thread=multi'],
    'icount': ['-icount', 'shift=3,align=off,sleep=off'],
}

CPU_ARGS = {
    'R4000': 'R4000',
    'R10000': 'R10000',
    'R14000': 'R14000',
    'R16000-4m': 'R16000,big-endian=on,reset-mode=0x3a005',
    'R16000-8m': 'R16000,big-endian=on,reset-mode=0x4a005',
    'R16000-16m': 'R16000,big-endian=on,reset-mode=0x5a005',
}

CASES = read_suite(Path(__file__).parent / 'roms/suite')
WORKERS = min(4, os.cpu_count() or 1)


def _run_rom_process(qemu_bin, rom, cpu, config, timeout):
    image = BUILD_DIR / 'tests/functional/mips64/roms' / (rom + '.bin')
    if not image.is_file():
        return None, f'Missing source-built ROM: {image}'
    machine = 'origin200' if cpu == 'R10000' else 'malta'
    cmd = [qemu_bin, '-M', machine, '-cpu', CPU_ARGS[cpu],
           '-nodefaults', '-display', 'none', '-no-reboot',
           '-semihosting', '-bios', str(image), *CONFIG_ARGS[config]]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors='replace', timeout=timeout)
    return proc.returncode, proc.stdout


class SGIRoms(QemuSystemTest):
    timeout = 180
    _tcg_checked = False
    _executor = None
    _futures = None

    @classmethod
    def tearDownClass(cls):
        if cls._executor is not None:
            cls._executor.shutdown(wait=True)
            cls._executor = None
            cls._futures = None
        super().tearDownClass()

    def _ensure_prereqs(self, cpu):
        cls = type(self)
        if not cls._tcg_checked:
            self.require_accelerator('tcg')
            cls._tcg_checked = True
        self.set_machine('origin200' if cpu == 'R10000' else 'malta')

    def _start_pool(self):
        cls = type(self)
        if cls._futures is not None:
            return
        # Only pre-launch the full matrix when no specific test was selected.
        if any(not arg.startswith('-') for arg in sys.argv[1:]):
            cls._futures = {}
            return
        self.set_machine('origin200')
        self.set_machine('malta')
        cls._executor = concurrent.futures.ThreadPoolExecutor(
            max_workers=WORKERS)
        # Start multi-CPU cases first so they overlap with the quick ones.
        ordered = sorted(CASES, key=lambda c: c.config == 'default')
        cls._futures = {
            (c.rom, c.cpu, c.config): cls._executor.submit(
                _run_rom_process, self.qemu_bin, c.rom, c.cpu, c.config,
                self.timeout)
            for c in ordered
        }

    def run_rom(self, rom, cpu, config):
        self._ensure_prereqs(cpu)
        self._start_pool()
        future = type(self)._futures.get((rom, cpu, config))
        if future is not None:
            rc, output = future.result()
        else:
            rc, output = _run_rom_process(self.qemu_bin, rom, cpu, config,
                                          self.timeout)
        self.assertIsNotNone(rc, output)
        self.assertEqual(rc, 0, output)
        self.assertIn('PASS ' + rom, output.splitlines(), output)


def add_case(rom, cpu, config):
    def test(self):
        self.run_rom(rom, cpu, config)
    name = f'test_{rom}_{cpu}_{config}'.replace('-', '_')
    if hasattr(SGIRoms, name):
        raise ValueError(f'Duplicate ROM case: {name}')
    setattr(SGIRoms, name, test)


for case in CASES:
    add_case(case.rom, case.cpu, case.config)


if __name__ == '__main__':
    QemuSystemTest.main()
