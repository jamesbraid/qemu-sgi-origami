#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check that scripts/rust/engines-pin.sh leaves every dependent lock complete.

Moves the pin in a fixture and checks each dependent's lock with --locked.
"""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[2]
SCRIPT = SOURCE / 'scripts/rust/engines-pin.sh'
ENGINES = 'subprojects/sgi-engines/crates'
# The tree's dependents, each with the path dependency's climb from its depth.
# The script's list once named only the first four, and so missed sgi-cobalt.
DEPENDENTS = {'rust/sgi-gpu': '../../',
              'rust/ati-r300': '../../',
              'rust/ati-r300/gpu-parity': '../../../',
              'rust/sgi-gpu-win-check': '../../',
              'rust/sgi-cobalt': '../../'}


def manifest(name, deps=''):
    return (f'[package]\nname = "{name}"\nversion = "0.1.0"\n'
            f'edition = "2021"\n\n[dependencies]\n{deps}')


class EnginesPin(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.env = {**os.environ, 'GIT_CONFIG_GLOBAL': os.devnull,
                    'GIT_CONFIG_SYSTEM': os.devnull,
                    'CARGO_NET_OFFLINE': 'true',
                    'CARGO_HOME': str(self.tmp / 'cargo')}

    def write(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding='utf-8')

    def git(self, *args):
        return subprocess.run(
            ['git', '-c', 'user.name=t', '-c', 'user.email=t@example.org',
             '-C', str(self.tmp / 'iris'), *args], check=True, env=self.env,
            capture_output=True, text=True).stdout.strip()

    def commit(self, message):
        self.git('add', '-A')
        self.git('commit', '-q', '-m', message)
        return self.git('rev-parse', 'HEAD')

    def make_engines(self):
        """Return the commits of a fixture engines repository: the second
        gives engine-a a dependency, as a real pin move does."""
        iris = self.tmp / 'iris'
        iris.mkdir()
        self.git('init', '-q')
        for name in ('engine-a', 'engine-b'):
            self.write(iris / f'crates/{name}/src/lib.rs', '')
        self.write(iris / 'crates/engine-b/Cargo.toml', manifest('engine-b'))
        self.write(iris / 'crates/engine-a/Cargo.toml', manifest('engine-a'))
        first = self.commit('first')
        self.write(iris / 'crates/engine-a/Cargo.toml',
                   manifest('engine-a', 'engine-b = { path = "../engine-b" }\n'))
        return first, self.commit('second')

    def make_root(self, revision):
        root = self.tmp / 'root'
        script = root / 'scripts/rust/engines-pin.sh'
        script.parent.mkdir(parents=True)
        shutil.copy2(SCRIPT, script)
        self.write(root / 'subprojects/sgi-engines.wrap',
                   f'[wrap-git]\nurl = file://{self.tmp / "iris"}\n'
                   f'revision = {revision}\n')
        self.write(root / 'subprojects/packagefiles/sgi-engines/Cargo.toml',
                   '[workspace]\nresolver = "2"\n'
                   'members = ["crates/engine-a", "crates/engine-b"]\n')
        for path, up in DEPENDENTS.items():
            self.write(root / path / 'src/lib.rs', '')
            self.write(root / path / 'Cargo.toml',
                       '[workspace]\n\n' + manifest(
                           Path(path).name,
                           f'engine-a = {{ path = "{up}{ENGINES}/engine-a" }}\n'))
        return root

    def cargo(self, root, path, *args):
        return subprocess.run(
            ['cargo', 'metadata', '--format-version', '1', *args],
            cwd=root / path, env=self.env, capture_output=True, text=True)

    def pin(self, root, revision):
        subprocess.run([root / 'scripts/rust/engines-pin.sh', revision],
                       check=True, env=self.env, capture_output=True, text=True)

    def test_a_pin_move_that_adds_a_dependency_completes_every_lock(self):
        first, second = self.make_engines()
        root = self.make_root(first)
        self.pin(root, first)
        for path in DEPENDENTS:
            self.assertEqual(self.cargo(root, path).returncode, 0, path)
            self.assertNotIn('engine-b', (root / path / 'Cargo.lock').read_text())

        self.pin(root, second)

        for path in DEPENDENTS:
            done = self.cargo(root, path, '--locked')
            self.assertEqual(done.returncode, 0, f'{path}: {done.stderr}')
            self.assertIn('name = "engine-b"',
                          (root / path / 'Cargo.lock').read_text())
        self.assertIn(f'revision = {second}',
                      (root / 'subprojects/sgi-engines.wrap').read_text())


if __name__ == '__main__':
    unittest.main()
