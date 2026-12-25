#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Unit tests for scripts/rust/run_workspace_tests.py."""

import contextlib
import importlib.util
import io
import json
import sys
import unittest
from pathlib import Path
from unittest import mock

SOURCE = Path(__file__).resolve().parents[2]
MODULE_PATH = SOURCE / 'scripts/rust/run_workspace_tests.py'
_SPEC = importlib.util.spec_from_file_location('run_workspace_tests', MODULE_PATH)
run_workspace_tests = importlib.util.module_from_spec(_SPEC)
sys.modules[_SPEC.name] = run_workspace_tests
_SPEC.loader.exec_module(run_workspace_tests)


class PackageNameTests(unittest.TestCase):
    def test_parses_pkgid_spec_formats(self):
        self.assertEqual(
            run_workspace_tests.package_name({
                'package_id': 'path+file:///src/crates/sgi-gpu-core#0.1.0',
            }),
            'sgi-gpu-core',
        )
        self.assertEqual(
            run_workspace_tests.package_name({
                'package_id': 'path+file:///src/dir#custom-pkg@0.2.0',
            }),
            'custom-pkg',
        )
        self.assertEqual(
            run_workspace_tests.package_name({
                'package_id': 'sgi-mgras 0.1.0 (path+file:///src/crates/sgi-mgras)',
            }),
            'sgi-mgras',
        )


class ParseArtifactsTests(unittest.TestCase):
    def test_filters_non_test_executables_and_deduplicates(self):
        lines = [
            json.dumps({
                'reason': 'compiler-message',
                'message': {'rendered': 'warning: unused\n'},
            }),
            json.dumps({
                'reason': 'compiler-artifact',
                'package_id': 'path+file:///src/crates/sgi-mgras#0.1.0',
                'manifest_path': '/src/crates/sgi-mgras/Cargo.toml',
                'target': {'name': 'qemu_replay', 'kind': ['example']},
                'profile': {'test': False},
                'executable': '/src/target/examples/qemu_replay',
            }),
            json.dumps({
                'reason': 'compiler-artifact',
                'package_id': 'path+file:///src/crates/sgi-gpu-core#0.1.0',
                'manifest_path': '/src/crates/sgi-gpu-core/Cargo.toml',
                'target': {'name': 'sgi_gpu_core', 'kind': ['lib']},
                'profile': {'test': True},
                'executable': '/src/target/deps/sgi_gpu_core-1234',
            }),
            json.dumps({
                'reason': 'compiler-artifact',
                'package_id': 'path+file:///src/crates/sgi-gpu-core#0.1.0',
                'manifest_path': '/src/crates/sgi-gpu-core/Cargo.toml',
                'target': {'name': 'sgi_gpu_core', 'kind': ['lib']},
                'profile': {'test': True},
                'executable': '/src/target/deps/sgi_gpu_core-1234',
            }),
        ]
        binaries, diagnostics = run_workspace_tests.parse_artifacts(lines)
        self.assertEqual(diagnostics, ['warning: unused\n'])
        self.assertEqual(len(binaries), 1)
        self.assertEqual(binaries[0].package, 'sgi-gpu-core')
        self.assertEqual(binaries[0].target, 'sgi_gpu_core')
        self.assertEqual(binaries[0].manifest_dir, '/src/crates/sgi-gpu-core')


class PrioritizeTests(unittest.TestCase):
    def test_orders_slow_targets_first(self):
        fast = run_workspace_tests.TestBinary('a', 'registers', '/e1', '/d1')
        fuzz = run_workspace_tests.TestBinary('sgi-gr2', 'fuzz', '/e2', '/d2')
        mgras = run_workspace_tests.TestBinary('sgi-mgras', 'sgi_mgras', '/e3', '/d3')
        self.assertEqual(
            [b.target for b in run_workspace_tests.prioritize([fast, fuzz, mgras])],
            ['sgi_mgras', 'fuzz', 'registers'],
        )


class SerialPackageEnvTests(unittest.TestCase):
    def test_forces_single_thread_for_serial_package(self):
        seen_envs = {}

        def fake_run(cmd, cwd=None, env=None, **kwargs):
            seen_envs[cmd[0]] = (cwd, env.get('RUST_TEST_THREADS'))
            return mock.Mock(returncode=0, stdout='ok\n')

        b_serial = run_workspace_tests.TestBinary(
            'sgi-gpu-core', 'sgi_gpu_core', '/exe/gpu', '/dir/gpu')
        b_other = run_workspace_tests.TestBinary(
            'sgi-gr2', 'fuzz', '/exe/fuzz', '/dir/gr2')

        with mock.patch.dict(run_workspace_tests.os.environ, {'RUST_TEST_THREADS': '8'}), \
                mock.patch.object(run_workspace_tests, 'resolve_cargo',
                                  return_value='/toolchain/bin/cargo'), \
                mock.patch.object(run_workspace_tests, 'compile_workspace',
                                  return_value=([b_serial, b_other], 0)), \
                mock.patch.object(run_workspace_tests, 'run_doctests', return_value=0), \
                mock.patch.object(run_workspace_tests.subprocess, 'run', side_effect=fake_run), \
                contextlib.redirect_stdout(io.StringIO()):
            rc = run_workspace_tests.main([
                '--cargo', 'cargo',
                '--manifest-path', '/w/Cargo.toml',
                '--target-dir', '/w/target',
                '--serial-pkg', 'sgi-gpu-core',
            ])
        self.assertEqual(rc, 0)
        self.assertEqual(seen_envs['/exe/gpu'], ('/dir/gpu', '1'))
        self.assertEqual(seen_envs['/exe/fuzz'], ('/dir/gr2', '8'))

    def test_propagates_cargo_and_toolchain_path(self):
        captured = {}

        def fake_run(cmd, cwd=None, env=None, **kwargs):
            captured['cargo'] = env.get('CARGO')
            captured['path_head'] = env.get('PATH', '').split(':')[0]
            captured['manifest_dir'] = env.get('CARGO_MANIFEST_DIR')
            return mock.Mock(returncode=0, stdout='')

        binary = run_workspace_tests.TestBinary(
            'idle-detect', 'c_abi', '/exe/c_abi', '/dir/idle-detect')
        with mock.patch.object(run_workspace_tests, 'resolve_cargo',
                               return_value='/toolchain/bin/cargo'), \
                mock.patch.object(run_workspace_tests, 'compile_workspace',
                                  return_value=([binary], 0)), \
                mock.patch.object(run_workspace_tests, 'run_doctests', return_value=0), \
                mock.patch.object(run_workspace_tests.subprocess, 'run', side_effect=fake_run), \
                contextlib.redirect_stdout(io.StringIO()):
            rc = run_workspace_tests.main([
                '--cargo', '/proxy/cargo',
                '--manifest-path', '/w/Cargo.toml',
                '--target-dir', '/w/target',
            ])
        self.assertEqual(rc, 0)
        self.assertEqual(captured['cargo'], '/toolchain/bin/cargo')
        self.assertEqual(captured['path_head'], '/toolchain/bin')
        self.assertEqual(captured['manifest_dir'], '/dir/idle-detect')

    def test_passes_features_to_both_cargo_runs(self):
        commands = []

        def fake_run(cmd, **kwargs):
            commands.append(cmd)
            return mock.Mock(returncode=0, stdout='')

        with mock.patch.object(run_workspace_tests, 'resolve_cargo',
                               return_value='cargo'), \
                mock.patch.object(run_workspace_tests.subprocess, 'run',
                                  side_effect=fake_run):
            run_workspace_tests.main([
                '--cargo', 'cargo',
                '--manifest-path', '/w/Cargo.toml',
                '--target-dir', '/w/target',
                '--features', 'sgi-mgras/gr4-jit',
            ])
        self.assertEqual(
            ['--features=sgi-mgras/gr4-jit' in c for c in commands],
            [True, True])

    def test_splits_lib_binary_with_filter_and_skip(self):
        lib_bin = run_workspace_tests.TestBinary(
            'sgi-mgras', 'sgi_mgras', '/exe/mgras', '/dir/mgras', is_lib=True)
        int_bin = run_workspace_tests.TestBinary(
            'sgi-mgras', 'scanout', '/exe/scanout', '/dir/mgras', is_lib=False)
        expanded = run_workspace_tests.expand_splits(
            [lib_bin, int_bin], ['sgi-mgras:dev::mgras::wgpu::tests'])
        self.assertEqual(
            [(b.target, b.extra_args) for b in expanded],
            [
                ('sgi_mgras[dev::mgras::wgpu::tests]', ('dev::mgras::wgpu::tests',)),
                ('sgi_mgras[other]', ('--skip', 'dev::mgras::wgpu::tests')),
                ('scanout', ()),
            ],
        )


if __name__ == '__main__':
    unittest.main()
