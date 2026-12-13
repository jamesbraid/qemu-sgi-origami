# SPDX-License-Identifier: BSD-3-Clause

import tempfile
import unittest
import importlib.util
import json
import os
import sys
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from unittest import mock
from pathlib import Path

CHECKER_PATH = Path(__file__).parents[1] / 'check-sgi-test-results.py'
spec = importlib.util.spec_from_file_location(
    'check_sgi_test_results', CHECKER_PATH)
checker = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = checker
spec.loader.exec_module(checker)

ResultError = checker.ResultError
read_expected = checker.read_expected
read_report = checker.read_report
rom_identities = checker.rom_identities
meson_test_identities = checker.meson_test_identities
validate = checker.validate


class CheckSgiTestResults(unittest.TestCase):
    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory()
        self.root = Path(self.tempdir.name)
        self.junit = self.root / 'testlog.junit.xml'
        self.expected = self.root / 'expected.txt'

    def tearDown(self):
        self.tempdir.cleanup()

    def write_report(self, body):
        self.junit.write_text(body, encoding='utf-8')

    def write_expected(self, body):
        self.expected.write_text(body, encoding='utf-8')

    def test_accepts_required_tap_subcases(self):
        self.write_report('''<testsuites tests="2" failures="0"
            errors="0" skipped="0">
          <testsuite name="functional" tests="2" failures="0"
              errors="0" skipped="0">
            <testcase name="OriginPromMatrix.test_prom_full_boot_1cpu"/>
            <testcase classname="IrixMiniroot" name="test_irix_miniroot"/>
          </testsuite>
        </testsuites>''')
        self.write_expected('OriginPromMatrix.test_prom_full_boot_1cpu\n'
                            'IrixMiniroot::test_irix_miniroot\n')

        expected = read_expected(self.expected)
        report = read_report(self.junit)
        validate(report, expected)

    def test_accepts_parent_suite_with_emitted_cases(self):
        suite = ('qemu.qemu:func-thorough+func-mips64-thorough+thorough / '
                 'func-mips64-sgi_roms')
        self.write_report(f'''<testsuites tests="2" failures="0"
            errors="0" skipped="0">
          <testsuite name="{suite}"
                     tests="2" failures="0" errors="0" skipped="0">
            <testcase classname="{suite}"
                      name="1 test_sgi_roms.SGIRoms.test_sext_R10000_default"/>
            <testcase classname="{suite}"
              name="2 test_sgi_roms.SGIRoms.test_llscscale_R10000_default"/>
          </testsuite>
        </testsuites>''')
        report = read_report(self.junit)
        validate(report, ['func-mips64-sgi_roms',
                           'SGIRoms.test_sext_R10000_default',
                           'SGIRoms.test_llscscale_R10000_default'])

    def test_accepts_native_exitcode_test_identity(self):
        self.write_report('''<testsuites tests="1">
          <testsuite name="qemu" tests="1">
            <testcase classname="qemu"
              name="qemu:func-quick+func-mips64 / func-mips64-lib_prom"/>
          </testsuite>
        </testsuites>''')
        validate(read_report(self.junit), ['func-mips64-lib_prom'])

    def test_accepts_parent_suite_named_by_newer_meson(self):
        suite = ('qemu.func-quick+func-mips64+sgi+sgi-functional - '
                 'qemu:func-mips64-sn0_smp')
        case = ('1 test_sn0_smp.SN0SMPMachine.'
                'test_rtc_poll_allows_peer_progress')
        self.write_report(f'''<testsuites tests="1" failures="0"
            errors="0" skipped="0">
          <testsuite name="{suite}"
                     tests="1" failures="0" errors="0" skipped="0">
            <testcase classname="{suite}"
              name="{case}"/>
          </testsuite>
        </testsuites>''')
        validate(read_report(self.junit),
                 ['func-mips64-sn0_smp',
                  'SN0SMPMachine.test_rtc_poll_allows_peer_progress'])

    def test_accepts_native_exitcode_identity_named_by_newer_meson(self):
        self.write_report('''<testsuites tests="1">
          <testsuite name="qemu" tests="1">
            <testcase classname="qemu"
              name="func-quick+func-mips64 - qemu:func-mips64-lib_prom"/>
          </testsuite>
        </testsuites>''')
        validate(read_report(self.junit), ['func-mips64-lib_prom'])

    def test_rejects_empty_or_missing_report(self):
        self.write_report('<testsuites tests="0"/>')
        self.write_expected('case\n')
        with self.assertRaisesRegex(ResultError, 'no testcases'):
            read_report(self.junit)
        self.junit.unlink()
        with self.assertRaisesRegex(ResultError, 'does not exist'):
            read_report(self.junit)

    def _write_prereq_skip(self, name):
        self.write_report(f'''<testsuite tests="2" failures="0"
            errors="0" skipped="1">
          <testcase name="required"/>
          <testcase name="1 /mips64/kona/renderer/real-gl">
            <skipped />
            <system-out>prerequisite unavailable: {name} (not set)</system-out>
          </testcase>
        </testsuite>''')

    def test_accepts_skip_of_a_declared_unavailable_prerequisite(self):
        self._write_prereq_skip('SGI_RENDER_NODE')
        read_report(self.junit, {'SGI_RENDER_NODE'})

    def test_host_memory_skip_needs_its_declaration(self):
        self._write_prereq_skip('HOST_MEMORY')
        read_report(self.junit, {'SGI_RENDER_NODE', 'HOST_MEMORY'})
        with self.assertRaisesRegex(ResultError, 'skipped testcases'):
            read_report(self.junit, {'SGI_RENDER_NODE'})

    def test_rejects_an_undeclared_host_memory_skip(self):
        self.write_report('''<testsuite tests="2" failures="0"
            errors="0" skipped="1">
          <testcase name="required"/>
          <testcase name="1 /mips64/sgi/synthetic-serial/origin3800-512p">
            <skipped />
            <system-out>needs 46 GiB for 128 nodes, host has 15 GiB</system-out>
          </testcase>
        </testsuite>''')
        with self.assertRaisesRegex(ResultError, 'skipped testcases'):
            read_report(self.junit, {'HOST_MEMORY'})

    def test_rejects_skip_of_an_undeclared_prerequisite(self):
        self._write_prereq_skip('TAP')
        with self.assertRaisesRegex(ResultError, 'skipped testcases'):
            read_report(self.junit, {'SGI_RENDER_NODE'})

    def test_rejects_prerequisite_skip_when_nothing_is_declared(self):
        self._write_prereq_skip('SGI_RENDER_NODE')
        with self.assertRaisesRegex(ResultError, 'skipped testcases'):
            read_report(self.junit)

    def test_declaration_comes_from_the_environment(self):
        self._write_prereq_skip('SGI_RENDER_NODE')
        self.write_expected('required\n')
        args = ['--junit', str(self.junit), '--expect', str(self.expected)]
        with mock.patch.dict(os.environ,
                             {'QEMU_TEST_UNAVAILABLE': 'TAP,SGI_RENDER_NODE'}):
            with redirect_stdout(StringIO()):
                self.assertEqual(checker.main(args), 0)
        with mock.patch.dict(os.environ, {'QEMU_TEST_UNAVAILABLE': 'TAP'}):
            with redirect_stderr(StringIO()):
                self.assertEqual(checker.main(args), 1)

    def test_rejects_skip_even_when_another_case_passes(self):
        self.write_report('''<testsuite tests="2" failures="0"
            errors="0" skipped="1">
          <testcase name="required"/>
          <testcase name="optional">
            <skipped message="asset unavailable"/>
          </testcase>
        </testsuite>''')
        with self.assertRaisesRegex(
                ResultError, 'skipped testcases'):
            read_report(self.junit)

    def test_rejects_skipped_mgras_case(self):
        # The split MGRAS binaries have no built-in optional skips.
        suite = ('qemu.qemu:qtest+qtest-mips64+slow+sgi+sgi-qtest / '
                 'qtest-mips64/sgi-mgras-migration-test')
        self.write_report(f'''<testsuite name="{suite}" tests="1"
            skipped="1">
          <testcase classname="{suite}"
                    name="156 /mips64/sgi/mgras/migration/any">
            <skipped/>
          </testcase>
        </testsuite>''')
        with self.assertRaisesRegex(ResultError, 'skipped testcases'):
            read_report(self.junit)

    def _write_tap(self, planned, reported, plan=True, extra=''):
        """A Meson JUnit suite whose TAP output has `reported` ok lines."""
        name = 'qemu.qtest+qtest-mips64 - qemu:qtest-mips64/launch-test'
        cases = ''.join(f'<testcase name="{n} /launch/case{n}" '
                        f'classname="{name}"/>'
                        for n in range(1, reported + 1))
        tap = ''.join(f'ok {n} /launch/case{n}\n'
                      for n in range(1, reported + 1))
        head = f'1..{planned}\n' if plan else ''
        self.write_report(f'''<testsuites tests="{reported}" errors="0"
            failures="0"><testsuite name="{name}" tests="{reported}"
            errors="0" failures="0" skipped="0" time="900.1">{cases}
            <system-out>TAP version 14
{head}{tap}{extra}</system-out></testsuite></testsuites>''')

    def test_accepts_a_run_that_reported_its_whole_plan(self):
        self._write_tap(3, 3)
        read_report(self.junit)
        self._write_tap(3, 3, plan=False, extra='1..3\n')
        read_report(self.junit)

    def test_rejects_a_killed_run_short_of_its_plan(self):
        # Meson's 900 s limit killed sgi-catalogue-launch-test after 188 of
        # 201 cases, and its JUnit carried no failure.
        self._write_tap(201, 3, extra='# Start of tezro-rack tests\n')
        with self.assertRaisesRegex(ResultError, 'planned 201.*reported 3'):
            read_report(self.junit)

    def test_rejects_a_plan_larger_than_the_reported_cases(self):
        self._write_tap(4, 3)
        with self.assertRaisesRegex(ResultError, 'planned 4.*reported 3'):
            read_report(self.junit)

    def test_rejects_tap_output_without_a_plan(self):
        self._write_tap(3, 3, plan=False)
        with self.assertRaisesRegex(ResultError, 'no TAP plan'):
            read_report(self.junit)

    def test_leaves_non_tap_and_empty_plan_runs_alone(self):
        self.write_report('''<testsuite name="qemu" tests="1">
          <testcase name="native-test"/></testsuite>''')
        read_report(self.junit)
        self.write_report('''<testsuite name="s" tests="1">
          <testcase name="1 a"/>
          <system-out>TAP version 14
1..0 # SKIP nothing to run
</system-out></testsuite>''')
        read_report(self.junit)

    def test_rejects_failure_and_error(self):
        for tag in ('failure', 'error'):
            with self.subTest(tag=tag):
                failures = 1 if tag == 'failure' else 0
                errors = 1 if tag == 'error' else 0
                self.write_report(f'''<testsuite tests="1" failures="{failures}"
                    errors="{errors}" skipped="0">
                  <testcase name="required">
                    <{tag}>bad</{tag}>
                  </testcase>
                </testsuite>''')
                with self.assertRaisesRegex(ResultError, 'failed testcases'):
                    read_report(self.junit)

    def test_rejects_incomplete_or_ambiguous_report(self):
        self.write_report('''<testsuite tests="1" failures="0"
            errors="0" skipped="0">
          <testcase name="actual"/>
        </testsuite>''')
        report = read_report(self.junit)
        with self.assertRaisesRegex(ResultError, 'missing'):
            validate(report, ['required'])
        with self.assertRaisesRegex(ResultError, 'declares 2 tests'):
            self.write_report('''<testsuite tests="2">
              <testcase name="actual"/>
            </testsuite>''')
            read_report(self.junit)

    def test_rejects_duplicate_expected_identities(self):
        self.write_expected('case\ncase\n')
        with self.assertRaisesRegex(ResultError, 'duplicate expected'):
            read_expected(self.expected)

    def test_lists_every_rom_case_from_the_native_manifest(self):
        manifest = (Path(__file__).parents[2] /
                    'tests/functional/mips64/roms/suite')
        identities = rom_identities(manifest)
        self.assertIn('SGIRoms.test_llscscale_R10000_default', identities)
        self.assertIn('SGIRoms.test_llscscale_R10000_4cpu_2node', identities)
        for rom in ('scachetags', 'scachedata'):
            for size in ('4m', '8m', '16m'):
                self.assertIn(f'SGIRoms.test_{rom}_R16000_{size}_default',
                              identities)
        self.assertIn('SGIRoms.test_icountslot_R16000_4m_icount', identities)
        for size in ('8m', '16m'):
            self.assertNotIn(f'SGIRoms.test_icountslot_R16000_{size}_icount',
                             identities)
        self.assertEqual(len(identities), 139)
        self.assertEqual(len(identities), len(set(identities)))

    def test_rejects_invalid_and_duplicate_rom_rows(self):
        for body, message in (
                ('bad R10000 unknown\n', 'invalid ROM option'),
                ('sext R10000\nsext R10000\n', 'duplicate ROM row'),
                ('sext R10000 R10000\n', 'invalid ROM suite row'),
                ('timed R10000 timed\n', 'invalid ROM suite row'),
                ('sext R10000 config:unknown\n', 'invalid ROM suite row')):
            with self.subTest(body=body):
                suite = self.root / 'suite'
                suite.write_text(body, encoding='utf-8')
                with self.assertRaisesRegex(ResultError, message):
                    rom_identities(suite)

    def test_lists_registered_tests_by_native_suite(self):
        tests = [
            {"name": "func-mips64-quick",
             "suite": ["qemu:func-quick", "qemu:func-mips64"]},
            {"name": "func-mips64-thorough",
             "suite": ["qemu:func-thorough", "qemu:func-mips64-thorough"]},
            {"name": "func-mips64-diagnostic",
             "suite": ["qemu:func-thorough", "qemu:func-mips64-thorough",
                       "qemu:func-diag"]},
            {"name": "func-mips64-install",
             "suite": ["qemu:func-thorough", "qemu:func-mips64-thorough",
                       "qemu:func-install"]},
            {"name": "qtest-aarch64/device-test", "suite": ["qemu:qtest"]},
        ]
        with mock.patch.object(checker.subprocess, 'check_output',
                               return_value=json.dumps(tests)):
            selected = meson_test_identities(
                Path('build'), suites=['func-mips64', 'func-mips64-thorough'],
                excluded_suites=['func-diag', 'func-install'])
        self.assertEqual(
            selected, ['func-mips64-quick', 'func-mips64-thorough'])

    def test_lists_registered_tests_by_exact_names(self):
        tests = [{"name": "func-mips64-one", "suite": ["qemu:func-diag"]},
                 {"name": "func-mips64-two", "suite": ["qemu:func-diag"]}]
        with mock.patch.object(checker.subprocess, 'check_output',
                               return_value=json.dumps(tests)):
            self.assertEqual(
                meson_test_identities(Path('build'), names=['func-mips64-two']),
                ['func-mips64-two'])
        with mock.patch.object(checker.subprocess, 'check_output',
                               return_value=json.dumps(tests)):
            with self.assertRaisesRegex(ResultError, 'not registered'):
                meson_test_identities(
                    Path('build'), names=['func-mips64-missing'])

    def test_rom_qualification_requires_registered_native_target(self):
        suite = (Path(__file__).parents[2] /
                 'tests/functional/mips64/roms/suite')
        tests = [{"name": "func-mips64-sgi_roms",
                  "suite": ["qemu:thorough"]}]
        with mock.patch.object(checker.subprocess, 'check_output',
                               return_value=json.dumps(tests)), \
                redirect_stdout(StringIO()) as output:
            status = checker.main([
                '--list-rom-identities', str(suite),
                '--require-rom-target', 'build'])
        self.assertEqual(status, 0)
        self.assertEqual(len(output.getvalue().splitlines()), 139)
        with mock.patch.object(checker.subprocess, 'check_output',
                               return_value='[]'), \
                redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            status = checker.main([
                '--list-rom-identities', str(suite),
                '--require-rom-target', 'build'])
        self.assertEqual(status, 1)


if __name__ == '__main__':
    unittest.main()
