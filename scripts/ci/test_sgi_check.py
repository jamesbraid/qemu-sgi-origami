#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check scripts/ci/sgi-check's qtest selection, sharding and results."""

import importlib.machinery
import argparse
import contextlib
import gzip
import importlib.util
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[2]
_LOADER = importlib.machinery.SourceFileLoader(
    'sgi_check', str(SOURCE / 'scripts/ci/sgi-check'))
_SPEC = importlib.util.spec_from_loader('sgi_check', _LOADER)
sgi_check = importlib.util.module_from_spec(_SPEC)
_LOADER.exec_module(sgi_check)

QOS_MESON = """\
qos_test_ss = ss.source_set()
qos_test_ss.add(
  'q-card-test.c',
  # 'commented-test.c',
  'other-card-test.c',
)
if have_virtfs
  qos_test_ss.add(files('q-9p-test.c'))
endif
qos_test_ss.add(files('nested-a-test.c'), 'nested-b-test.c')
"""

BASE = """\
slow_qtests = {
  # A comment about the first test.
  'a-test': 60,
  'b-test': 120,
}

foreach test : qtests
  test(test)
endforeach
"""


# What the last full shard lists of the Visual Workstation's i386 qtests: all
# but the slow ones, plus a generic i386 test it must leave out.
QUICK_VISWS = sgi_check.VISWS_QUICK_QTESTS
FULL_I386 = [*QUICK_VISWS, *sgi_check.AIC7880_QTESTS]
VISWS_LISTING = ''.join(f'{name}\n' for name in (
    *FULL_I386, 'qtest-i386/pxe-test'))
SLOW_VISWS_LISTING = ''.join(
    f'{name}\n' for name in sorted(sgi_check.VISWS_SLOW_QTESTS))


class ChangedTableTests(unittest.TestCase):
    def changed(self, new):
        return sgi_check.changed_table_tests(BASE, new)

    def test_unchanged(self):
        self.assertEqual(self.changed(BASE), set())

    def test_timeout_change_selects_that_test(self):
        self.assertEqual(
            self.changed(BASE.replace("'b-test': 120,", "'b-test': 180,")),
            {'b-test'})

    def test_added_and_removed_entries(self):
        new = BASE.replace("  'b-test': 120,\n", "  'c-test': 30,\n")
        self.assertEqual(self.changed(new), {'b-test', 'c-test'})

    def test_comment_only_change_selects_nothing(self):
        new = BASE.replace('# A comment', '# Another comment')
        self.assertEqual(self.changed(new), set())

    def test_trailing_comment_is_an_entry(self):
        new = BASE.replace("'b-test': 120,", "'b-test': 180,  # measured")
        self.assertEqual(self.changed(new), {'b-test'})

    def test_edit_outside_the_tables_is_other(self):
        self.assertIsNone(self.changed(BASE.replace('test(test)',
                                                    'test(test, x)')))

    def test_entry_without_comma_is_other(self):
        self.assertIsNone(self.changed(BASE.replace("'b-test': 120,",
                                                    "'b-test': 180")))

    def test_two_entries_on_one_line_is_other(self):
        self.assertIsNone(self.changed(BASE.replace(
            "'b-test': 120,", "'b-test': 180, 'c-test': 30,")))

    def test_multi_line_value_is_other(self):
        self.assertIsNone(self.changed(BASE.replace(
            "'b-test': 120,", "'b-test':\n    180,")))

    def test_missing_table_is_other(self):
        new = BASE.replace("slow_qtests = {", "other_qtests = {")
        self.assertIsNone(self.changed(new))

    def test_tree_meson_build_parses(self):
        text = (SOURCE / sgi_check.QTEST_MESON).read_text(encoding='utf-8')
        tables, _ = sgi_check.qtest_tables(text)
        self.assertIsNotNone(tables)
        self.assertEqual(set(tables), set(sgi_check.QTEST_TABLES))
        self.assertTrue(all(tables.values()))


class RegisterTestSelection(unittest.TestCase):
    def test_extractor_and_marked_pages_select_the_test(self):
        edited = sgi_check.register_tables_edited
        self.assertTrue(edited('scripts/ci/sgi-register-tables.py'))
        self.assertTrue(edited('docs/system/mips/sgi/hardware/heart.rst'))

    def test_unmarked_pages_and_other_files_select_nothing(self):
        edited = sgi_check.register_tables_edited
        self.assertFalse(edited('docs/system/mips/sgi/hardware/bic.rst'))
        self.assertFalse(edited('docs/system/mips/sgi/removed-page.rst'))
        self.assertFalse(edited('hw/misc/sgi-heart.c'))


class ChdIotestSelection(unittest.TestCase):
    def test_the_driver_its_library_and_its_test_select_it(self):
        edited = sgi_check.chd_iotest_edited
        self.assertTrue(edited(['block/chd.c']))
        self.assertTrue(edited(['subprojects/libchdman.wrap']))
        self.assertTrue(edited(
            ['subprojects/packagefiles/libchdman/qemu-chd-shim.cpp']))
        self.assertTrue(edited(['tests/qemu-iotests/tests/chd.out']))
        self.assertTrue(edited(['hw/misc/sgi-heart.c', 'block/chd.c']))

    def test_other_block_and_test_files_select_nothing(self):
        edited = sgi_check.chd_iotest_edited
        self.assertFalse(edited([]))
        self.assertFalse(edited(['block/qcow2.c', 'block/meson.build']))
        self.assertFalse(edited(['subprojects/libslirp.wrap']))
        self.assertFalse(edited(['tests/qemu-iotests/tests/backup-discard']))
        self.assertFalse(edited(['tests/qtest/sgi-heart-test.c']))

    def test_no_base_selects_nothing(self):
        self.assertEqual(sgi_check.select_chd_iotest(None), [])

    def test_a_change_to_the_driver_selects_the_registered_test(self):
        with mock.patch.object(sgi_check, 'merge_base', return_value='abc'), \
                mock.patch.object(sgi_check, 'output',
                                  return_value='block/chd.c\n'):
            self.assertEqual(sgi_check.select_chd_iotest('origin/x'),
                             [sgi_check.CHD_IOTEST])
        with mock.patch.object(sgi_check, 'merge_base', return_value='abc'), \
                mock.patch.object(sgi_check, 'output',
                                  return_value='block/qcow2.c\n'):
            self.assertEqual(sgi_check.select_chd_iotest('origin/x'), [])


class RustDevices(unittest.TestCase):
    def test_the_ci_build_enables_rust(self):
        self.assertIn('--enable-rust', sgi_check.CONFIGURE_ARGS)
        self.assertIn('--enable-sgi-gpu', sgi_check.CONFIGURE_ARGS)

    def test_the_build_must_select_the_rust_devices(self):
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / 'mips64-softmmu-config-devices.mak'
            config.write_text('CONFIG_SGI_BIC_BOARD_INTERFACE_C=y\n')
            with self.assertRaises(SystemExit):
                sgi_check.check_rust_devices(Path(tmp))
            config.write_text('\n'.join(sgi_check.RUST_DEVICE_CONFIGS) + '\n')
            sgi_check.check_rust_devices(Path(tmp))

    def test_the_rust_device_qtests_have_sources(self):
        for name in sgi_check.RUST_DEVICE_QTESTS:
            stem = name.split('/', 1)[1]
            self.assertTrue((SOURCE / 'tests/qtest' / f'{stem}.c').is_file())


class DebugTcgFlag(unittest.TestCase):
    def configure_args(self, *cli_args):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'run') as run, \
                mock.patch.object(sgi_check, 'check_rust_devices'):
            sgi_check.main(['--build', str(Path(tmp) / 'b'), 'build',
                            '--configure-only', *cli_args])
            return run.call_args_list[0].args[0]

    def test_default_build_omits_debug_tcg(self):
        self.assertNotIn('--enable-debug-tcg', sgi_check.CONFIGURE_ARGS)
        self.assertNotIn('--enable-debug-tcg', self.configure_args())

    def test_debug_tcg_flag_enables_debug_tcg(self):
        self.assertIn('--enable-debug-tcg',
                      self.configure_args('--debug-tcg'))


class Ia64Target(unittest.TestCase):
    def configure_args(self, ia64, visws=False):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'run') as run, \
                mock.patch.object(sgi_check, 'check_rust_devices'):
            sgi_check.build(argparse.Namespace(
                build=Path(tmp) / 'b', online=False, ia64=ia64, visws=visws))
            return run.call_args_list[0].args[0]

    def test_only_the_full_build_adds_the_target(self):
        self.assertIn('--target-list=mips64-softmmu',
                      self.configure_args(False))
        self.assertIn('--target-list=mips64-softmmu,ia64-softmmu',
                      self.configure_args(True))

    def test_full_qtest_fails_without_ia64_tests(self):
        class Listing(FakeBuild):
            def list_meson_tests(self, dest, *selection):
                dest.write_text('qtest-mips64/a-test\n')

        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(SystemExit) as caught:
                sgi_check.full_qtest(Listing(Path(tmp), {}), 1, 1)
        self.assertIn('ia64', str(caught.exception))

    def test_full_qtest_runs_ia64_tests_but_not_the_excluded_ones(self):
        class Listing(FakeBuild):
            ran = None
            selection = None

            def list_meson_tests(self, dest, *selection):
                self.selection = selection
                dest.write_text('qtest-mips64/a-test\nqtest-ia64/qos-test\n'
                                'qtest-ia64/qom-test\n'
                                'qtest-ia64/ia64-cpu-test\n' + VISWS_LISTING)

            def meson_test(self, logbase, args, expect, **kw):
                self.ran = list(args)

        with tempfile.TemporaryDirectory() as tmp:
            build = Listing(Path(tmp), {})
            sgi_check.full_qtest(build, 1, 1)
        self.assertIn('qemu:qtest-ia64', build.selection)
        self.assertIn('qemu:qtest-mips64', build.selection)
        self.assertEqual(sorted(build.ran), sorted([
            'qtest-ia64/ia64-cpu-test', 'qtest-ia64/qom-test',
            'qtest-mips64/a-test', *FULL_I386]))

    def test_full_qtest_non_final_shard_skips_ia64(self):
        class Listing(FakeBuild):
            ran = None
            selection = None

            def list_meson_tests(self, dest, *selection):
                self.selection = selection
                dest.write_text('qtest-mips64/a-test\nqtest-mips64/b-test\n')

            def meson_test(self, logbase, args, expect, **kw):
                self.ran = list(args)

        with tempfile.TemporaryDirectory() as tmp:
            build = Listing(Path(tmp), {})
            with mock.patch.object(sgi_check, 'functional_preload',
                                   return_value=[0, 0]):
                sgi_check.full_qtest(build, 1, 2)
        self.assertNotIn('qemu:qtest-ia64', build.selection)
        self.assertIn('qemu:qtest-mips64', build.selection)
        self.assertTrue(build.ran)


class VisWSQtests(unittest.TestCase):
    """The Visual Workstation's i386 qtests are built and run by CI."""

    MESON = (SOURCE / sgi_check.QTEST_MESON).read_text(encoding='utf-8')

    def configure_args(self, *cli_args):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'run') as run, \
                mock.patch.object(sgi_check, 'check_rust_devices'):
            sgi_check.main(['--build', str(Path(tmp) / 'b'), 'build',
                            '--configure-only', *cli_args])
            return run.call_args_list[0].args[0]

    def test_only_a_visws_build_adds_the_i386_target(self):
        self.assertIn('--target-list=mips64-softmmu', self.configure_args())
        self.assertIn('--target-list=mips64-softmmu,i386-softmmu',
                      self.configure_args('--visws'))
        self.assertIn('--target-list=mips64-softmmu,ia64-softmmu,i386-softmmu',
                      self.configure_args('--ia64', '--visws'))

    def test_the_full_and_nightly_builds_ask_for_it(self):
        for name in ('build.yml', 'nightly.yml'):
            text = (SOURCE / '.github/workflows' / name).read_text()
            args = [line for line in text.splitlines()
                    if line.strip().startswith('BUILD_ARGS: --ia64')]
            self.assertTrue(args, name)
            for line in args:
                self.assertIn('--visws', line)

    def test_paths_that_edit_the_visws_select_a_visws_build(self):
        for path in ('hw/i386/sgi/sgi-visws-flash.c',
                     'hw/i386/sgi/visws-io-trace.h',
                     'rust/hw/i386/sgi-arsenic/src/lib.rs',
                     'rust/sgi-cobalt/src/lib.rs',
                     'tests/qtest/visws-test.c',
                     'tests/qtest/sgi-cobalt-engine-test.c',
                     'tests/qtest/meson.build', 'tests/qtest/sgi-test.h',
                     'subprojects/sgi-engines.wrap', 'rust/sgi-gpu/src/lib.rs',
                     'hw/display/sgi/gpu-lend.c',
                     'include/hw/display/sgi/gpu-lend.h',
                     'include/hw/display/sgi-gpu-engine.h',
                     'hw/audio/sgi-rad1-audio.c',
                     'scripts/ci/sgi-check',
                     'scripts/ci/runner-setup',
                     '.github/workflows/build.yml'):
            with self.subTest(path=path):
                self.assertTrue(sgi_check.path_needs_visws(path))
        for path in ('hw/mips/sgi/ip27.c', 'rust/ati-r300/src/lib.rs',
                     'tests/qtest/sgi-heart-test.c', 'hw/audio/sgi-rad2.c',
                     'subprojects/dtc.wrap', 'target/i386/cpu.c',
                     'scripts/ci/sgi-docs-lint.py'):
            with self.subTest(path=path):
                self.assertFalse(sgi_check.path_needs_visws(path))

    def test_needs_visws_cli(self):
        def run_cli(changed):
            out = io.StringIO()
            with mock.patch.object(sgi_check, 'merge_base',
                                   return_value='fork'), \
                    mock.patch.object(sgi_check, 'output',
                                      return_value='\n'.join(changed) + '\n'), \
                    contextlib.redirect_stdout(out):
                sgi_check.main(['needs-visws', '--base', 'abc'])
            return out.getvalue().strip()

        self.assertEqual(run_cli(['hw/mips/sgi/ip27.c']), 'false')
        self.assertEqual(run_cli(['hw/mips/sgi/ip27.c',
                                  'hw/i386/sgi/sgi-cobalt.c']), 'true')

    def test_every_visws_qtest_in_meson_build_is_listed(self):
        block = '\n'.join(re.findall(r'(?ms)^qtests_i386 \+?=(.*?)\n\n',
                                     self.MESON))
        code = '\n'.join(line.split('#', 1)[0] for line in block.splitlines())
        found = {f'qtest-i386/{name}'
                 for name in re.findall(r"'([^']+-test)'", code)
                 if name.startswith(('sgi-', 'visws-', 'pc87307-'))}
        self.assertEqual(
            found, {f'qtest-i386/{stem}' for stem in sgi_check.VISWS_STEMS})

    def test_a_grouped_visws_qtest_runs_as_its_groups(self):
        groups = {f'qtest-i386/sgi-cobalt-engine-test-{name}'
                  for name in sgi_check.groups_of('sgi-cobalt-engine-test')}
        self.assertTrue(groups)
        self.assertNotIn('qtest-i386/sgi-cobalt-engine-test',
                         sgi_check.VISWS_QTESTS)
        self.assertLessEqual(groups, set(sgi_check.VISWS_SLOW_QTESTS))
        self.assertEqual(
            sgi_check.qtest_targets('sgi-cobalt-engine-test'), groups)

    def test_the_slow_ones_are_in_the_slow_table(self):
        table = re.search(r'(?ms)^slow_qtests = \{(.*?)^\}', self.MESON).group(1)
        slow = {f'qtest-i386/{name}'
                for name in re.findall(r"^  '([^']+)':", table, re.M)}
        self.assertEqual(slow & set(sgi_check.VISWS_QTESTS),
                         sgi_check.VISWS_SLOW_QTESTS)

    def run_last_shard(self, listing, thorough=False):
        class Listing(FakeBuild):
            ran = None

            def list_meson_tests(self, dest, *selection):
                dest.write_text(listing)

            def meson_test(self, logbase, args, expect, **kw):
                self.ran = list(args)

        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            build = Listing(Path(tmp), {})
            sgi_check.full_qtest(build, 1, 1, thorough=thorough)
        return build.ran

    def test_the_full_run_runs_them_and_no_other_i386_test(self):
        ran = self.run_last_shard('qtest-mips64/a-test\nqtest-ia64/q-test\n' +
                                  VISWS_LISTING)
        self.assertLessEqual(set(QUICK_VISWS), set(ran))
        self.assertLessEqual(set(sgi_check.AIC7880_QTESTS), set(ran))
        self.assertNotIn('qtest-i386/pxe-test', ran)

    def test_editing_the_aic7880_qtest_selects_and_builds_it(self):
        groups = {f'qtest-i386/aic7880-test-{name}'
                  for name in sgi_check.groups_of('aic7880-test')}
        self.assertTrue(groups)
        self.assertEqual(set(sgi_check.AIC7880_QTESTS), groups)
        self.assertEqual(sgi_check.qtest_targets('aic7880-test'), groups)
        for path in ('tests/qtest/aic7880-test.c',
                     'tests/qtest/aic7880-test-groups.txt'):
            self.assertTrue(sgi_check.path_needs_visws(path), path)

    def test_the_full_run_fails_when_one_is_not_registered(self):
        listing = 'qtest-mips64/a-test\nqtest-ia64/q-test\n' + ''.join(
            f'{name}\n' for name in QUICK_VISWS[1:])
        with self.assertRaises(SystemExit) as caught:
            self.run_last_shard(listing)
        self.assertIn(QUICK_VISWS[0], str(caught.exception))

    def test_the_full_run_wants_every_aic7880_group(self):
        missing = sgi_check.AIC7880_QTESTS[-1]
        listing = 'qtest-mips64/a-test\nqtest-ia64/q-test\n' + ''.join(
            f'{name}\n' for name in FULL_I386 if name != missing)
        with self.assertRaises(SystemExit) as caught:
            self.run_last_shard(listing)
        self.assertIn(missing, str(caught.exception))

    def test_the_thorough_run_wants_the_slow_ones_too(self):
        listing = 'qtest-mips64/a-test\nqtest-ia64/q-test\n' + VISWS_LISTING
        with self.assertRaises(SystemExit) as caught:
            self.run_last_shard(listing, thorough=True)
        self.assertIn('qtest-i386/sgi-visws-lend-test', str(caught.exception))
        ran = self.run_last_shard(
            listing + ''.join(f'{name}\n' for name in
                              sorted(sgi_check.VISWS_SLOW_QTESTS)),
            thorough=True)
        self.assertLessEqual(set(sgi_check.VISWS_QTESTS), set(ran))


class QtestShards(unittest.TestCase):
    DURATIONS = {'a': 600, 'b': 300, 'c': 300, 'd': 100, 'e': 50}

    def test_shards_cover_every_test_once(self):
        tests = list(self.DURATIONS) + ['new-1', 'new-2']
        shards, _ = sgi_check.qtest_shards(tests, self.DURATIONS, 3)
        flat = [test for shard in shards for test in shard]
        self.assertEqual(sorted(flat), sorted(tests))

    def test_split_ignores_input_order(self):
        tests = list(self.DURATIONS)
        forward, _ = sgi_check.qtest_shards(tests, self.DURATIONS, 2)
        backward, _ = sgi_check.qtest_shards(tests[::-1], self.DURATIONS, 2)
        self.assertEqual(forward, backward)

    def test_finish_is_the_larger_of_longest_test_and_sum_over_processes(self):
        durations = {'long': 800, 's1': 100, 's2': 100, 's3': 100}
        shards, finishes = sgi_check.qtest_shards(
            list(durations), durations, 1, processes=4)
        self.assertEqual(finishes, [800])
        shards, finishes = sgi_check.qtest_shards(
            ['a', 'b', 'c', 'd', 'e'], {t: 100 for t in 'abcde'}, 1,
            processes=4)
        self.assertEqual(finishes, [125])

    def test_a_pole_test_does_not_share_a_shard_with_a_full_load(self):
        # Summed durations would split these 1200/1200. The long test
        # holds its shard for 800 s whatever runs beside it, so the rest
        # must go elsewhere or the run waits longer than the pole.
        durations = {'long': 800, **{f's{i}': 100 for i in range(16)}}
        shards, finishes = sgi_check.qtest_shards(
            list(durations), durations, 2, processes=4)
        self.assertEqual(max(finishes), 800)
        self.assertIn('long', shards[0])

    def test_preload_lightens_that_shard(self):
        durations = {f't{i}': 100 for i in range(8)}
        shards, finishes = sgi_check.qtest_shards(
            list(durations), durations, 2, preload=[100, 0], processes=2)
        self.assertEqual([len(shard) for shard in shards], [3, 5])
        self.assertEqual(finishes, [250, 250])

    def test_unmeasured_test_counts_as_the_median(self):
        _, finishes = sgi_check.qtest_shards(['a', 'new'], {'a': 10, 'b': 30},
                                             1, processes=1)
        self.assertEqual(finishes, [20])

    def test_tree_durations_finish_together_or_at_the_pole(self):
        durations = sgi_check.read_durations(sgi_check.QTEST_DURATIONS)
        pole = max(durations.values())
        for count in (2, 3):
            preload = sgi_check.functional_preload(count)
            shards, finishes = sgi_check.qtest_shards(
                list(durations), durations, count, preload)
            self.assertTrue(all(shards))
            # No split can beat the longest test or an even division of
            # the work; this one must come within 5% of the larger.
            even = (sum(durations.values()) / sgi_check.QTEST_PROCESSES +
                    sum(preload)) / count
            self.assertLess(max(finishes), 1.05 * max(pole, even))

    def test_functional_share_is_share_one_of_a_real_split(self):
        self.assertEqual(sgi_check.functional_preload(1), [0])
        self.assertEqual(sgi_check.functional_preload(3),
                         [sgi_check.FUNCTIONAL_LOAD_S, 0, 0])

    def test_timeouts_and_failures_are_not_durations(self):
        text = ('1/2 s / qtest-mips64/a   TIMEOUT   200.03s\n'
                '2/2 s / qtest-mips64/b   FAIL   3.00s\n'
                '2/2 s / qtest-mips64/c   OK   4.00s\n')
        self.assertEqual(sgi_check.median_durations([text]),
                         {'qtest-mips64/c': 4})


class QtestPartition(unittest.TestCase):
    """Every qtest runs in exactly one part, whatever the part count."""

    def parts(self, tests, durations, count):
        """Each job's qtests, computed as each job does, from its own run."""
        return [sgi_check.qtest_shards(
                    list(reversed(tests)) if index % 2 else tests,
                    durations, count,
                    sgi_check.functional_preload(count))[0][index]
                for index in range(count)]

    def check(self, tests, durations, count):
        parts = self.parts(tests, durations, count)
        flat = [test for part in parts for test in part]
        self.assertEqual(sorted(flat), sorted(tests))
        self.assertEqual(len(flat), len(set(flat)))

    def test_every_count_runs_each_test_once(self):
        durations = sgi_check.read_durations(sgi_check.QTEST_DURATIONS)
        tests = sorted(durations) + ['qtest-mips64/new-1',
                                     'qtest-mips64/new-2']
        for count in range(1, 9):
            with self.subTest(count=count):
                self.check(tests, durations, count)

    def test_few_tests_leave_a_part_empty_not_duplicated(self):
        self.check(['t1', 't2'], {'t1': 5, 't2': 5}, 3)


class QtestDurations(unittest.TestCase):
    CONSOLE = (
        '2026-10-06T23:53:11.6Z  1/69 qemu:qtest+qtest-mips64+slow / '
        'qtest-mips64/qom-test      OK     36.90s   15 subtests passed\n'
        '2026-10-06T23:53:14.4Z  2/69 qemu:qtest+qtest-mips64+sgi / '
        'qtest-mips64/sn0-hub-test  SKIP    0.01s\n'
        '2026-10-06T23:53:14.5Z  1/44 qemu:unit+sgi / test-onewire   OK   '
        '0.06s\n')

    def test_console_lines_name_only_qtests(self):
        self.assertEqual(list(sgi_check.log_durations(self.CONSOLE)),
                         [('qtest-mips64/qom-test', 36.9),
                          ('qtest-mips64/sn0-hub-test', 0.01)])

    def test_json_lines(self):
        text = json.dumps({'name': 'qtest-mips64/a', 'duration': 2.5}) + '\n' \
            + json.dumps({'name': 'func-x', 'duration': 9}) + '\n'
        self.assertEqual(list(sgi_check.log_durations(text)),
                         [('qtest-mips64/a', 2.5)])

    def test_median_across_logs(self):
        logs = [f'1/2 s / qtest-mips64/a   OK   {seconds}s\n'
                for seconds in (10, 100, 12)]
        logs.append('1/2 s / qtest-mips64/b   OK   7s\n')
        self.assertEqual(sgi_check.median_durations(logs),
                         {'qtest-mips64/a': 12, 'qtest-mips64/b': 7})


class RunConcurrently(unittest.TestCase):
    def test_commands_overlap_up_to_the_worker_count(self):
        # Each command waits until the other has started, so this passes
        # only if two run at once, and times out if they ran one by one.
        script = ('import pathlib, sys, time\n'
                  'me, other = map(pathlib.Path, sys.argv[1:3])\n'
                  'me.touch()\n'
                  'end = time.time() + 20\n'
                  'while not other.exists():\n'
                  '    assert time.time() < end, "never overlapped"\n'
                  '    time.sleep(0.01)\n')
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            a, b = Path(tmp, 'a'), Path(tmp, 'b')
            codes = sgi_check.run_concurrently(
                [('one', [sys.executable, '-c', script, a, b]),
                 ('two', [sys.executable, '-c', script, b, a])], 2, tmp)
        self.assertEqual(codes, {'one': 0, 'two': 0})

    def test_one_worker_runs_one_at_a_time(self):
        script = ('import pathlib, sys, time\n'
                  'lock = pathlib.Path(sys.argv[1])\n'
                  'assert not lock.exists(), "overlapped"\n'
                  'lock.touch(); time.sleep(0.2); lock.unlink()\n')
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            lock = Path(tmp, 'lock')
            codes = sgi_check.run_concurrently(
                [(name, [sys.executable, '-c', script, lock])
                 for name in 'abc'], 1, tmp)
        self.assertEqual(codes, {'a': 0, 'b': 0, 'c': 0})

    def test_every_exit_status_and_output_is_kept(self):
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(out):
            codes = sgi_check.run_concurrently(
                [('ok', [sys.executable, '-c', 'print("fine")']),
                 ('bad', [sys.executable, '-c',
                          'import sys; print("broke"); sys.exit(3)'])],
                2, tmp)
        self.assertEqual(codes, {'ok': 0, 'bad': 3})
        self.assertIn('fine\n', out.getvalue())
        self.assertIn('broke\n', out.getvalue())
        self.assertIn('finish bad: exit 3', out.getvalue())


class RunScriptsTests(unittest.TestCase):
    def test_a_failure_names_its_label_and_skips_nothing(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), \
                self.assertRaises(SystemExit) as raised:
            sgi_check.run_scripts(
                [('bad', [sys.executable, '-c', 'raise SystemExit(3)']),
                 ('ok', [sys.executable, '-c', 'print("ran")'])])
        self.assertEqual(raised.exception.code, 'failed: bad')
        self.assertIn('ran\n', out.getvalue())

    def test_all_passing_returns(self):
        with contextlib.redirect_stdout(io.StringIO()):
            sgi_check.run_scripts(
                [('ok', [sys.executable, '-c', 'pass'])])


class FakeBuild(sgi_check.Build):
    """A Build whose Meson runs are Python one-liners."""

    def __init__(self, path, exits):
        super().__init__(path)
        self.exits = exits
        self.checked = []
        self.built = []

    def meson_command(self, logbase, args, *a, **kw):
        return [sys.executable, '-c',
                f'import sys; sys.exit({self.exits[logbase]})']

    def check_report(self, logbase, expect):
        self.checked.append((logbase, expect))
        if logbase in self.exits and self.exits[logbase] == 'report':
            sys.exit('bad report')

    def test_prerequisites(self, names=(), suites=()):
        return ['tool']

    def ninja(self, *targets):
        self.built.append(targets)


class MesonTestsConcurrently(unittest.TestCase):
    JOBS = [('a', ['x'], 'a.expected'), ('b', ['y'], 'b.expected'),
            ('c', ['z'], 'c.expected')]

    def run_jobs(self, exits):
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            build = FakeBuild(Path(tmp), exits)
            try:
                build.meson_tests_concurrently(self.JOBS, 3)
                error = None
            except SystemExit as exc:
                error = str(exc)
        return build, error

    def test_all_pass(self):
        build, error = self.run_jobs({'a': 0, 'b': 0, 'c': 0})
        self.assertIsNone(error)
        self.assertEqual(build.built, [('tool',)])
        self.assertEqual(sorted(build.checked),
                         [('a', 'a.expected'), ('b', 'b.expected'),
                          ('c', 'c.expected')])

    def test_every_failure_is_reported_and_every_report_checked(self):
        build, error = self.run_jobs({'a': 1, 'b': 0, 'c': 2})
        self.assertEqual(error, 'failed: a, c')
        self.assertEqual(len(build.checked), 3)

    def test_a_bad_report_fails_a_passing_run(self):
        build, error = self.run_jobs({'a': 0, 'b': 'report', 'c': 0})
        self.assertEqual(error, 'failed: b')
        self.assertEqual(len(build.checked), 3)


class MesonTestProcesses(unittest.TestCase):
    """The tests see how many Meson runs at once, for their memory check."""

    class EnvBuild(sgi_check.Build):
        def meson_command(self, logbase, args, *a, **kw):
            return [sys.executable, '-c',
                    'import os, sys; sys.exit(int(os.environ.get('
                    '"QEMU_TEST_PROCESSES", "0")))']

        def check_report(self, logbase, expect):
            pass

    def exit_status(self, processes):
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.dict(os.environ):
            os.environ.pop('QEMU_TEST_PROCESSES', None)
            build = self.EnvBuild(Path(tmp))
            try:
                build.meson_test('p', ['x'], 'p.expected',
                                 processes=processes)
            except subprocess.CalledProcessError as exc:
                return exc.returncode
            return 0

    def test_the_process_count_reaches_the_tests(self):
        self.assertEqual(self.exit_status(4), 4)

    def test_no_count_leaves_it_unset(self):
        self.assertEqual(self.exit_status(None), 0)


class FailingTests(unittest.TestCase):
    LOG = "\n".join(json.dumps(entry) for entry in (
        {"name": "qtest-mips64/a-test", "result": "OK", "duration": 1.5},
        {"name": "qtest-mips64/b-test", "result": "TIMEOUT",
         "duration": 60.2, "returncode": -15,
         "stdout": "\n".join(f"line {i}" for i in range(100))},
        {"name": "qtest-mips64/c-test", "result": "ERROR", "duration": 3.0,
         "returncode": -6, "stdout": "ERROR:x:y: assertion failed"},
        {"name": "qtest-mips64/d-test", "result": "SKIP", "duration": 0.1},
        {"name": "qtest-mips64/e-test", "result": "FAIL", "duration": 9.0},
        {"name": "qtest-mips64/f-test", "result": "FAIL", "duration": 9.0},
    )) + "\n"

    def test_only_bad_results_are_listed_in_log_order(self):
        failed = sgi_check.failed_tests(self.LOG)
        self.assertEqual([f['name'].split('/')[1] for f in failed],
                         ['b-test', 'c-test', 'e-test', 'f-test'])

    def test_the_tail_is_the_last_lines_of_the_output(self):
        tail = sgi_check.failed_tests(self.LOG)[0]['tail']
        self.assertEqual(len(tail), sgi_check.FAILING_TAIL_LINES)
        self.assertEqual(tail[-1], 'line 99')

    def test_the_summary_names_the_first_tests_and_counts_the_rest(self):
        summary = sgi_check.failing_summary(sgi_check.failed_tests(self.LOG))
        self.assertEqual(summary, 'b-test TIMEOUT 60s, c-test ERROR 3s, '
                                  'e-test FAIL 9s and 1 more')

    def test_a_log_without_failures_has_none(self):
        self.assertEqual(sgi_check.failed_tests(
            '{"name": "t", "result": "OK"}\nnot json\n'), [])

    def run_failing(self, log):
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()) as out:
            build = FakeBuild(Path(tmp), {'p': 1})
            logs = Path(tmp) / 'meson-logs'
            logs.mkdir()
            if log is not None:
                (logs / 'p-qemu_thorough.json').write_text(log)
            with self.assertRaises(subprocess.CalledProcessError):
                build.meson_test('p', ['x'], 'p.expected')
            kept = Path(tmp) / sgi_check.FAILING_TESTS_FILE
            return out.getvalue(), (kept.read_text() if kept.exists()
                                    else None)

    def test_a_failed_run_prints_the_tails_and_keeps_the_names(self):
        printed, kept = self.run_failing(self.LOG)
        self.assertIn('4 failed test(s) in p', printed)
        self.assertIn('ERROR:x:y: assertion failed', printed)
        self.assertIn('line 99', printed)
        self.assertNotIn('line 10\n', printed)
        self.assertEqual(kept, 'b-test TIMEOUT 60s, c-test ERROR 3s, '
                               'e-test FAIL 9s and 1 more\n')

    def test_expected_failures_are_not_failures(self):
        self.assertEqual(sgi_check.failed_tests(
            '{"name": "t", "result": "EXPECTEDFAIL"}\n'), [])

    def test_a_new_build_forgets_an_earlier_runs_names(self):
        with tempfile.TemporaryDirectory() as tmp:
            kept = Path(tmp) / sgi_check.FAILING_TESTS_FILE
            kept.write_text('old-test FAIL 1s\n')
            sgi_check.Build(Path(tmp))
            self.assertFalse(kept.exists())

    def test_the_first_invocations_names_are_kept(self):
        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            build = FakeBuild(Path(tmp), {})
            logs = Path(tmp) / 'meson-logs'
            logs.mkdir()
            (logs / 'p-x.json').write_text(self.LOG)
            (logs / 'q-x.json').write_text(
                '{"name": "qtest-mips64/z-test", "result": "FAIL"}\n')
            build.report_failures('p')
            build.report_failures('q')
            kept = (Path(tmp) / sgi_check.FAILING_TESTS_FILE).read_text()
        self.assertIn('b-test TIMEOUT', kept)
        self.assertNotIn('z-test', kept)

    def test_a_failure_with_no_failed_test_keeps_nothing(self):
        printed, kept = self.run_failing(None)
        self.assertIsNone(kept)


class ReportFailureScript(unittest.TestCase):
    """runner-setup report-failure puts the failed tests in the status."""

    def publish(self, failing_file):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / 'build-ci').mkdir()
            if failing_file is not None:
                (tmp / 'build-ci/failing-tests.txt').write_text(failing_file)
            (tmp / 'step').write_text('qtest-3-of-3: run this part\n')
            bin_dir = tmp / 'bin'
            bin_dir.mkdir()
            curl = bin_dir / 'curl'
            curl.write_text('#!/bin/sh\nwhile [ $# -gt 0 ]; do\n'
                            '  [ "$1" = -d ] && printf %s "$2" > '
                            f'{tmp}/posted\n  shift\ndone\n')
            curl.chmod(0o755)
            env = dict(os.environ, PATH=f'{bin_dir}:{os.environ["PATH"]}',
                       CI_STEP=str(tmp / 'step'), FORGE_API='http://x',
                       FORGE_TOKEN='t', RUN_URL='http://x/run',
                       COMMIT_SHA='abc')
            subprocess.run(['bash', str(SOURCE / 'scripts/ci/runner-setup'),
                            'report-failure'], cwd=tmp, env=env, check=True,
                           stdout=subprocess.DEVNULL)
            return json.loads((tmp / 'posted').read_text())['description']

    def test_the_description_names_the_failed_tests(self):
        self.assertEqual(
            self.publish('b-test TIMEOUT 60s, c-test ERROR 3s\n'),
            'qtest-3-of-3: run this part: b-test TIMEOUT 60s, '
            'c-test ERROR 3s ')

    def test_without_a_list_the_description_is_the_step(self):
        self.assertEqual(self.publish(None), 'qtest-3-of-3: run this part')

    def test_the_description_fits_a_status(self):
        self.assertLessEqual(len(self.publish('x' * 400 + '\n')), 250)


class FullFunctional(unittest.TestCase):
    """The parallel functional part keeps every run and its expectations."""

    def jobs(self):
        captured = {}

        def concurrently(build, jobs, workers, names=(), suites=()):
            captured.update(jobs=jobs, workers=workers, names=names,
                            suites=suites)

        def required(build, module, test_class, dest, selected=None):
            dest.write_text(f'{test_class}\n', encoding='utf-8')
            return ['--test-args', 'sel'] if selected else []

        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check.Build, 'ninja'), \
                mock.patch.object(sgi_check, 'run'), \
                mock.patch.object(sgi_check, 'required_cases', required), \
                mock.patch.object(sgi_check.Build, 'list_meson_tests'), \
                mock.patch.object(sgi_check.Build,
                                  'meson_tests_concurrently', concurrently):
            sgi_check.full_functional(sgi_check.Build(Path(tmp)))
        return captured

    def test_every_invocation_is_kept_with_its_expectation(self):
        got = self.jobs()
        by_logbase = {logbase: (args, Path(expected).name)
                      for logbase, args, expected in got['jobs']}
        want = {logbase: ([*(['--test-args', 'sel'] if selected else []),
                           target], f'{logbase}.expected')
                for target, logbase, _, _, selected
                in sgi_check.FULL_FUNCTIONAL}
        want['full-rom'] = (['func-mips64-sgi_roms'], 'full-rom.expected')
        want['full-unit'] = (['--suite', 'qemu:sgi-unit'],
                             'full-unit.expected')
        self.assertEqual(by_logbase, want)
        self.assertEqual(len(got['jobs']), len(want))

    def test_the_longest_start_first_and_workers_are_bounded(self):
        got = self.jobs()
        self.assertEqual([logbase for logbase, *_ in got['jobs']][:4],
                         list(sgi_check.LONGEST_FUNCTIONAL_FIRST))
        self.assertEqual(got['workers'], sgi_check.FUNCTIONAL_PROCESSES)
        self.assertIn('func-mips64-sgi_roms', got['names'])
        self.assertEqual(got['suites'], ['sgi-unit'])

    def test_full_rust_crates_runs_without_rebuilding_qemu(self):
        calls = []
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check.Build, 'list_meson_tests') as lst, \
                mock.patch.object(sgi_check.Build, 'meson_test',
                                  lambda self, logbase, args, expect, **kw:
                                  calls.append((logbase, args, kw))):
            sgi_check.full_rust_crates(sgi_check.Build(Path(tmp)))
        lst.assert_called_once()
        self.assertEqual(calls, [('full-rust-crates',
                                  ['--suite', 'qemu:sgi-rust-crates'],
                                  {'rebuild': False})])

    def test_build_configure_only_skips_ninja(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'run') as run, \
                mock.patch.object(sgi_check, 'check_rust_devices') as chk:
            sgi_check.main(['--build', str(Path(tmp) / 'b'),
                            'build', '--configure-only'])
        self.assertEqual(len(run.call_args_list), 1)
        self.assertEqual(run.call_args_list[0].args[0][0],
                         sgi_check.SOURCE / 'configure')
        chk.assert_not_called()


class TestPrerequisites(unittest.TestCase):
    def test_selected_tests_name_their_dependencies_only(self):
        tests = [{'name': 'func-a', 'suite': ['qemu:func'], 'depends': ['t1']},
                 {'name': 'func-b', 'suite': ['qemu:func'], 'depends': ['t2']},
                 {'name': 'unit-1', 'suite': ['qemu:sgi-unit'],
                  'depends': ['t3', 't1']}]
        targets = [{'id': 't1', 'filename': ['/b/one']},
                   {'id': 't2', 'filename': ['/b/two']},
                   {'id': 't3', 'filename': ['/b/sub/three']}]
        answers = iter([json.dumps(tests), json.dumps(targets)])
        build = sgi_check.Build(Path('/b'))
        with mock.patch.object(sgi_check, 'output',
                               lambda *a, **kw: next(answers)):
            got = build.test_prerequisites(['func-a'], ['sgi-unit'])
        self.assertEqual(got, ['one', 'sub/three'])

    def test_non_default_only_skips_default_targets(self):
        tests = [{'name': 'func-a', 'suite': ['qemu:func'],
                  'depends': ['t1', 't2']}]
        targets = [{'id': 't1', 'filename': ['/b/qemu-system-mips64'],
                    'build_by_default': True},
                   {'id': 't2', 'filename': ['/b/roms/a.bin'],
                    'build_by_default': False}]
        answers = iter([json.dumps(tests), json.dumps(targets)])
        build = sgi_check.Build(Path('/b'), rebuild=False)
        with mock.patch.object(sgi_check, 'output',
                               lambda *a, **kw: next(answers)):
            got = build.test_prerequisites(['func-a'])
        self.assertEqual(got, ['roms/a.bin'])


class SmokeQtestSetup(unittest.TestCase):
    """Pull requests run the quick setup; the full run stays thorough."""

    # a-test is quick, b-test is in the slow suite.
    SUITES = {'qtest-mips64/a-test': {'qtest', 'qtest-mips64'},
              'qtest-mips64/b-test': {'qtest', 'qtest-mips64', 'slow'}}

    def run_smoke(self, qtests, named=None, suites=None, base=None):
        calls = []
        self.out = io.StringIO()

        def list_meson_tests(build, dest, *selection):
            calls.append(('list', None, selection))
            Path(dest).write_text('expected\n', encoding='utf-8')

        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'script_suites'), \
                mock.patch.object(sgi_check, 'rom_suite') as rom, \
                mock.patch.object(sgi_check, 'required_cases',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_qtests',
                                  return_value=qtests) as self.select, \
                mock.patch.object(sgi_check.Build, 'ninja') as ninja, \
                mock.patch.object(sgi_check.Build, 'registered_tests',
                                  return_value=suites or self.SUITES), \
                mock.patch.object(sgi_check, 'diff_needs_visws',
                                  return_value=bool(base)), \
                mock.patch.object(sgi_check, 'select_rust_crates',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_chd_iotest',
                                  return_value=[]), \
                mock.patch.object(sgi_check.Build, 'list_meson_tests',
                                  list_meson_tests), \
                mock.patch.object(sgi_check.Build, 'meson_test',
                                  lambda self, logbase, args, *a, **kw:
                                  calls.append((logbase, args, kw))), \
                mock.patch.object(sgi_check.Build, 'meson_tests_concurrently',
                                  lambda self, jobs, workers, names=(), suites=():
                                  [calls.append((logbase, args, {
                                      'workers': workers,
                                      'names': list(names),
                                      'suites': list(suites)}))
                                   for logbase, args, _ in jobs]), \
                contextlib.redirect_stdout(self.out):
            sgi_check.smoke(argparse.Namespace(build=Path(tmp), base=base,
                                               qtests=named))
            selected = (Path(tmp) / 'selected-qtests.txt').read_text()
        # The boots and the ROM suite belong to the full run; only the
        # quick generated-ROM tests run here.
        rom.assert_not_called()
        built = ninja.call_args.args
        self.assertFalse([t for t in built if 'linux' in t or 'smp.' in t])
        return calls, selected

    def test_qtests_run_quick(self):
        calls, _ = self.run_smoke(['qtest-mips64/a-test'])
        runs = {logbase: kw for logbase, _, kw in calls if logbase != 'list'}
        rom = sorted(f'smoke-{logbase}' for _, logbase, *_
                     in sgi_check.GENERATED_ROM_FUNCTIONAL)
        self.assertEqual(sorted(runs), sorted(['smoke-qtest', 'smoke-unit',
                                               'smoke-device-qtest',
                                               'smoke-rust'] + rom))
        self.assertEqual(runs['smoke-qtest']['setup'], 'qemu:quick')
        self.assertEqual(runs['smoke-device-qtest']['setup'], 'qemu:quick')
        self.assertEqual(runs['smoke-unit']['workers'],
                         sgi_check.FUNCTIONAL_PROCESSES)
        self.assertEqual(runs['smoke-unit']['suites'], ['sgi-unit'])
        self.assertEqual(runs['smoke-unit']['names'],
                         [t for t, *_ in sgi_check.GENERATED_ROM_FUNCTIONAL])
        for name in rom:
            self.assertEqual(runs[name]['workers'],
                             sgi_check.FUNCTIONAL_PROCESSES)

    def test_every_pull_request_runs_the_display_conformance_suite(self):
        calls, _ = self.run_smoke([])
        args = {logbase: args for logbase, args, _ in calls
                if logbase == 'smoke-device-qtest'}['smoke-device-qtest']
        meson = (SOURCE / 'tests/qtest/meson.build').read_text()
        prefix = 'qtest-mips64/display-shm-conformance-'
        for name in sgi_check.DISPLAY_CONFORMANCE_QTESTS:
            self.assertIn(name, args)
            # Meson must register the name, or the run would list nothing.
            self.assertTrue(name.startswith(prefix))
            self.assertIn(f"'{name[len(prefix):]}': [", meson)
        self.assertIn(f"test('{prefix}' + name", meson)

    def device_qtests(self, **kw):
        calls, _ = self.run_smoke([], **kw)
        return {logbase: args for logbase, args, _ in calls
                if logbase == 'smoke-device-qtest'}['smoke-device-qtest']

    def test_a_visws_build_runs_the_quick_visws_qtests(self):
        suites = dict(self.SUITES)
        suites.update({name: {'qtest', 'qtest-i386'}
                       for name in sgi_check.VISWS_QUICK_QTESTS})
        args = self.device_qtests(suites=suites, base='abc')
        self.assertLessEqual(set(sgi_check.VISWS_QUICK_QTESTS), set(args))
        self.assertFalse(set(sgi_check.VISWS_SLOW_QTESTS) & set(args))

    def test_a_selected_visws_qtest_runs_once(self):
        suites = dict(self.SUITES)
        suites.update({name: {'qtest', 'qtest-i386'}
                       for name in sgi_check.VISWS_QUICK_QTESTS})
        calls, _ = self.run_smoke([], named='qtest-i386/visws-test',
                                  suites=suites, base='abc')
        runs = [args for logbase, args, _ in calls
                if logbase.startswith('smoke-') and 'qtest' in logbase]
        self.assertEqual(
            sum(args.count('qtest-i386/visws-test') for args in runs), 1)
        self.assertIn('qtest-i386/sgi-arsenic-test',
                      [t for args in runs for t in args])

    def test_the_pull_request_workflow_scopes_the_i386_build(self):
        text = (SOURCE / '.github/workflows/build.yml').read_text()
        self.assertRegex(
            text, r"visws=\$\(python3 scripts/ci/sgi-check needs-visws "
                  r'--base "\$PR_BASE_SHA"\)')
        linux = re.search(r'(?ms)^  linux-build:.*?^  [a-z-]+:\n', text).group(0)
        args = re.search(r'BUILD_ARGS: (.*)', linux).group(1)
        self.assertIn("outputs.visws == 'true' && '--visws'", args)

    def test_a_build_without_i386_runs_none_of_them(self):
        args = self.device_qtests()
        self.assertFalse(set(sgi_check.VISWS_QTESTS) & set(args))

    def test_a_visws_change_on_a_build_without_i386_fails(self):
        with self.assertRaises(SystemExit) as caught:
            self.device_qtests(base='abc')
        self.assertIn('i386', str(caught.exception))

    def test_no_rebuild_builds_non_default_device_qtest_prerequisites(self):
        prereq_calls = []
        built = []

        def fake_prereqs(build, names=(), suites=()):
            prereq_calls.append(list(names))
            if set(names) & set(sgi_check.DISPLAY_CONFORMANCE_QTESTS):
                return ['display-conformance']
            return []

        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'script_suites'), \
                mock.patch.object(sgi_check, 'required_cases',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_qtests',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_rust_crates',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_chd_iotest',
                                  return_value=[]), \
                mock.patch.object(sgi_check.Build, 'ninja',
                                  lambda self, *t: built.append(t)), \
                mock.patch.object(sgi_check.Build, 'test_prerequisites',
                                  fake_prereqs), \
                mock.patch.object(sgi_check.Build, 'registered_tests',
                                  return_value=self.SUITES), \
                mock.patch.object(sgi_check.Build, 'list_meson_tests',
                                  lambda self, dest, *s: Path(dest).write_text(
                                      'expected\n', encoding='utf-8')), \
                mock.patch.object(sgi_check.Build, 'meson_test'), \
                mock.patch.object(sgi_check.Build, 'meson_tests_concurrently'), \
                contextlib.redirect_stdout(io.StringIO()):
            sgi_check.smoke(argparse.Namespace(build=Path(tmp), base=None,
                                               qtests=None, no_rebuild=True))
        self.assertIn(('display-conformance',), built)
        self.assertTrue(any(set(sgi_check.DISPLAY_CONFORMANCE_QTESTS) <= set(c)
                            for c in prereq_calls))

    def test_named_qtests_replace_the_selection(self):
        _, selected = self.run_smoke(['unused'], named='qtest-mips64/a-test')
        self.select.assert_not_called()
        self.assertEqual(selected, 'qtest-mips64/a-test\n')

    def parsed_qtests(self, env):
        with mock.patch.dict(os.environ, env), \
                mock.patch.object(sgi_check, 'smoke') as smoke:
            sgi_check.main(['--build', '/nonexistent', 'smoke'])
        return smoke.call_args.args[0].qtests

    def test_qtests_default_to_the_dispatch_environment(self):
        self.assertEqual(self.parsed_qtests({'SMOKE_QTESTS': 'a b'}), 'a b')

    def test_a_blank_qtests_value_names_nothing(self):
        self.assertEqual(self.parsed_qtests({'SMOKE_QTESTS': ' \t'}), '')

    def test_named_qtests_skip_the_time_budget(self):
        name = 'qtest-mips64/a-test'
        with mock.patch.object(sgi_check, 'SMOKE_QTEST_BUDGET_S', 10), \
                mock.patch.object(sgi_check, 'read_durations',
                                  return_value={name: 100}), \
                mock.patch.object(sgi_check, 'qtest_ranks',
                                  return_value={name: 1}):
            calls, _ = self.run_smoke([], named=name)
        args = {logbase: args for logbase, args, _ in calls}
        self.assertEqual(args['smoke-qtest'], [name])

    def test_a_named_qtest_the_quick_setup_excludes_fails(self):
        with self.assertRaisesRegex(SystemExit, 'qtest-mips64/b-test'):
            self.run_smoke([], named='qtest-mips64/b-test')

    def test_only_the_tests_quick_keeps_are_named(self):
        calls, selected = self.run_smoke(['qtest-mips64/a-test',
                                          'qtest-mips64/b-test'])
        self.assertEqual(selected,
                         'qtest-mips64/a-test\nqtest-mips64/b-test\n')
        lists = [sel for kind, _, sel in calls if kind == 'list']
        self.assertEqual(lists[0][0], '--names-from')
        args = {logbase: args for logbase, args, _ in calls}
        self.assertEqual(args['smoke-qtest'], ['qtest-mips64/a-test'])

    def test_over_budget_selection_keeps_the_newest_and_the_tip(self):
        suites = {f'qtest-mips64/{n}': {'qtest-mips64'} for n in 'abc'}
        durations = {'qtest-mips64/a': 100, 'qtest-mips64/b': 200,
                     'qtest-mips64/c': 300}
        ranks = {'qtest-mips64/c': 0, 'qtest-mips64/a': 1,
                 'qtest-mips64/b': 2}
        with mock.patch.object(sgi_check, 'SMOKE_QTEST_BUDGET_S', 250), \
                mock.patch.object(sgi_check, 'read_durations',
                                  return_value=durations), \
                mock.patch.object(sgi_check, 'qtest_ranks',
                                  return_value=ranks), \
                mock.patch.object(self, 'SUITES', suites):
            calls, _ = self.run_smoke(sorted(suites))
        args = {logbase: args for logbase, args, _ in calls}
        self.assertEqual(args['smoke-qtest'], ['qtest-mips64/c'])
        self.assertIn('smoke run over budget: the qtests the tip commit '
                      'edits take an estimated 300 s against 250 s, and '
                      'run anyway', self.out.getvalue())
        self.assertIn('over the 250 s budget): qtest-mips64/a qtest-mips64/b',
                      self.out.getvalue())

    def test_qos_test_runs_thorough_beside_the_quick_tests(self):
        suites = {'qtest-mips64/a-test': {'qtest-mips64'},
                  sgi_check.QOS_TEST: {'qtest-mips64', 'slow'}}
        with mock.patch.object(self, 'SUITES', suites):
            calls, _ = self.run_smoke(sorted(suites))
        args = {logbase: (args, kw) for logbase, args, kw in calls}
        self.assertEqual(args['smoke-qtest'][0], ['qtest-mips64/a-test'])
        self.assertEqual(args['smoke-qos-qtest'],
                         ([sgi_check.QOS_TEST], {}))

    def test_qos_test_alone_runs_without_a_quick_run(self):
        with mock.patch.object(self, 'SUITES',
                               {sgi_check.QOS_TEST: {'slow'}}):
            calls, _ = self.run_smoke([sgi_check.QOS_TEST])
        logbases = [logbase for logbase, _, _ in calls]
        self.assertIn('smoke-qos-qtest', logbases)
        self.assertNotIn('smoke-qtest', logbases)

    def test_over_budget_qos_test_is_left_to_the_full_run(self):
        suites = {sgi_check.QOS_TEST: {'slow'}}
        with mock.patch.object(sgi_check, 'SMOKE_QTEST_BUDGET_S', 3), \
                mock.patch.object(sgi_check, 'read_durations',
                                  return_value={sgi_check.QOS_TEST: 5}), \
                mock.patch.object(self, 'SUITES', suites):
            calls, _ = self.run_smoke([sgi_check.QOS_TEST])
        self.assertNotIn('smoke-qos-qtest',
                         [logbase for logbase, _, _ in calls])
        self.assertIn('over the 3 s budget', self.out.getvalue())

    def test_no_selected_qtest_runs_none(self):
        for qtests in ([], ['qtest-mips64/b-test']):
            with self.subTest(qtests=qtests):
                calls, _ = self.run_smoke(qtests)
                self.assertNotIn('smoke-qtest',
                                 [logbase for logbase, _, _ in calls])
                self.assertIn('smoke-unit',
                              [logbase for logbase, _, _ in calls])


class FitBudget(unittest.TestCase):
    DURATIONS = {'a': 100, 'b': 200, 'c': 50, 'd': 500}

    def fit(self, tests, ranks, budget=300, default=150):
        return sgi_check.fit_budget(tests, self.DURATIONS, ranks, budget,
                                    default)

    def test_the_most_recently_edited_come_first(self):
        # b (rank 1) and a (2) fit; c (3) would pass 300 and is the oldest.
        self.assertEqual(self.fit(['c', 'a', 'b'], {'a': 2, 'b': 1, 'c': 3}),
                         (['a', 'b'], ['c']))

    def test_the_budget_drops_the_oldest_not_the_dearest(self):
        # Cheapest first would keep c and a; the newest edits come first.
        self.assertEqual(self.fit(['a', 'b', 'c'], {'a': 3, 'b': 1, 'c': 2},
                                  budget=250),
                         (['b', 'c'], ['a']))

    def test_the_same_commit_takes_the_cheapest_first(self):
        self.assertEqual(self.fit(['a', 'b'], {'a': 1, 'b': 1}, budget=150),
                         (['a'], ['b']))

    def test_the_tip_commits_tests_run_over_budget(self):
        self.assertEqual(self.fit(['d', 'a'], {'d': 0, 'a': 1}),
                         (['d'], ['a']))

    def test_the_tip_commit_counts_against_the_rest(self):
        self.assertEqual(self.fit(['b', 'a', 'c'], {'a': 0, 'b': 1, 'c': 2},
                                  budget=300),
                         (['a', 'b'], ['c']))

    def test_choice_ignores_input_order(self):
        tests, ranks = ['d', 'b', 'a', 'c'], {'d': 0, 'a': 1, 'b': 1, 'c': 2}
        self.assertEqual(self.fit(tests, ranks), self.fit(tests[::-1], ranks))

    def test_unmeasured_test_counts_as_the_default(self):
        self.assertEqual(self.fit(['a', 'new'], {'a': 1, 'new': 2}, 200),
                         (['a'], ['new']))

    def test_tree_budget_and_default_are_set(self):
        self.assertGreater(sgi_check.SMOKE_QTEST_BUDGET_S, 0)
        self.assertGreater(sgi_check.UNMEASURED_QTEST_S, 0)


class CommitRecency(unittest.TestCase):
    """Rank what the pull request's commits edit, newest first."""

    COMMITS = {'c3': ['rust/ati-r300/a.rs'],
               'c2': ['rust/sgi-gpu/b.rs', 'rust/ati-r300/c.rs'],
               'c1': ['rust/psitech-rad4/d.rs', 'subprojects/sgi-engines.wrap']}

    def output(self, cmd):
        if 'rev-list' in cmd:
            return 'c3\nc2\nc1\n'
        return '\n'.join(self.COMMITS[cmd[cmd.index('-r') + 1]]) + '\n'

    def ranks(self, base='abc'):
        with mock.patch.object(sgi_check, 'output', self.output), \
                mock.patch.object(sgi_check, 'merge_base',
                                  return_value='fork'):
            return sgi_check.crate_ranks(base)

    def test_a_crate_ranks_by_its_newest_commit(self):
        self.assertEqual(self.ranks(), {'rust-ati-r300-tests': 0,
                                        'rust-sgi-gpu-tests': 1,
                                        'rust-psitech-rad4-tests': 2,
                                        'rust-sgi-engines-tests': 2})

    def test_no_base_ranks_nothing(self):
        self.assertEqual(self.ranks(None), {})

    def test_qtests_rank_by_their_newest_commit(self):
        commits = {'c2': ['tests/qtest/a-test.c'],
                   'c1': ['tests/qtest/a-test.c', 'tests/qtest/c-test.c']}

        def output(cmd):
            if 'rev-list' in cmd:
                return 'c2\nc1\n'
            if 'show' in cmd:
                return ''  # meson.build, read for the qos-test sources
            return '\n'.join(commits[cmd[cmd.index('-r') + 1]]) + '\n'

        registered = {'qtest-mips64/a-test', 'qtest-mips64/c-test'}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'tests/qtest').mkdir(parents=True)
            for name in ('a-test.c', 'c-test.c'):
                (root / 'tests/qtest' / name).write_text('', encoding='utf-8')
            with mock.patch.object(sgi_check, 'SOURCE', root), \
                    mock.patch.object(sgi_check, 'output', output), \
                    mock.patch.object(sgi_check, 'merge_base',
                                      return_value='fork'), \
                    mock.patch.object(sgi_check.Build, 'registered_tests',
                                      return_value=registered):
                ranks = sgi_check.qtest_ranks(
                    sgi_check.Build(root / 'build'), 'abc', registered)
        self.assertEqual(ranks, {'qtest-mips64/a-test': 0,
                                 'qtest-mips64/c-test': 1})


class SelectRustCrates(unittest.TestCase):
    """A pull request runs the SGI crates whose files it edits."""

    def select(self, changed, base='abc'):
        def output(cmd):
            # git lists only what the pathspecs after -- match.
            specs = cmd[cmd.index('--') + 1:]
            return ''.join(f'{path}\n' for path in changed if any(
                path == spec or path.startswith(spec + '/')
                for spec in specs))

        with mock.patch.object(sgi_check, 'output', output), \
                mock.patch.object(sgi_check, 'merge_base',
                                  return_value='fork'):
            return sgi_check.select_rust_crates(base)

    def test_an_edited_crate_selects_its_own_tests(self):
        self.assertEqual(
            self.select(['rust/ati-r300/src/lib.rs',
                         'rust/ati-r300/tests/ffi.rs', 'hw/misc/x.c']),
            ['rust-ati-r300-tests'])

    def test_a_pin_bump_selects_every_engine_crate(self):
        want = ['rust-sgi-engines-tests']
        self.assertEqual(self.select(['subprojects/sgi-engines.wrap']), want)
        self.assertEqual(
            self.select(['subprojects/packagefiles/sgi-engines/Cargo.lock']),
            want)

    def test_a_name_that_only_starts_alike_selects_nothing(self):
        self.assertEqual(self.select(['rust/ati-r300-other/a.rs']), [])

    def test_no_base_or_no_crate_edit_selects_nothing(self):
        self.assertEqual(self.select(['rust/ati-r300/a.rs'], base=None), [])
        self.assertEqual(self.select(['hw/misc/x.c', 'rust/hw/y.rs']), [])

    def test_smoke_runs_the_newest_crates_that_fit_and_the_tip_crate(self):
        calls = []
        out = io.StringIO()
        picked = ['rust-ati-r300-tests', 'rust-sgi-gpu-tests',
                  'rust-sgi-engines-tests']
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'script_suites'), \
                mock.patch.object(sgi_check, 'required_cases',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_qtests',
                                  return_value=[]), \
                mock.patch.object(sgi_check, 'select_rust_crates',
                                  return_value=picked), \
                mock.patch.object(sgi_check, 'crate_ranks',
                                  return_value={'rust-sgi-engines-tests': 0,
                                                'rust-sgi-gpu-tests': 1,
                                                'rust-ati-r300-tests': 2}), \
                mock.patch.object(sgi_check, 'SMOKE_RUST_BUDGET_S', 300), \
                mock.patch.object(sgi_check.Build, 'ninja'), \
                mock.patch.object(sgi_check.Build, 'registered_tests',
                                  return_value={}), \
                mock.patch.object(sgi_check.Build, 'list_meson_tests',
                                  lambda self, dest, *sel: Path(dest)
                                  .write_text('x\n', encoding='utf-8')), \
                mock.patch.object(sgi_check.Build, 'meson_test',
                                  lambda self, logbase, args, *a, **kw:
                                  calls.append((logbase, args))), \
                mock.patch.object(sgi_check.Build, 'meson_tests_concurrently',
                                  lambda self, jobs, workers, names=(), suites=():
                                  [calls.append((logbase, args))
                                   for logbase, args, _ in jobs]), \
                contextlib.redirect_stdout(out):
            sgi_check.smoke(argparse.Namespace(build=Path(tmp), base=None,
                                               qtests=None))
        args = dict(calls)
        # sgi-engines (240 s) is the tip's; sgi-gpu (45) fits beside it, ati-r300 (30) no.
        self.assertEqual(args['smoke-rust-crates'],
                         ['rust-sgi-engines-tests', 'rust-sgi-gpu-tests'])
        self.assertIn('over the 300 s budget): rust-ati-r300-tests',
                      out.getvalue())
        # The generic rust run leaves the crates' cargo tests out.
        self.assertIn('qemu:sgi-rust-crates', args['smoke-rust'])


class SelectQtests(unittest.TestCase):
    """A pull request runs the qtests whose own files it edits."""

    REGISTERED = {name: set() for name in (
        'qtest-mips64/a-test', 'qtest-mips64/b-test',
        'qtest-mips64/c-test', 'qtest-mips64/g-test',
        'qtest-mips64/g-test-one', 'qtest-mips64/g-test-two',
        'qtest-mips64/qos-test', 'qtest-i386/visws-test')}
    GROUPS = '# A comment.\none /mips64/g/x\ntwo /mips64/g/y\none /mips64/g/z\n'

    def select(self, changed, base='abc', fork='fork', new_meson=None,
               groups=False, qos=False):
        """Select with `changed` as the paths the diff reports."""
        def output(cmd, **kwargs):
            if cmd[3] == 'diff':
                return '\n'.join(changed) + '\n'
            return BASE

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            if groups:
                (root / 'tests/qtest').mkdir(parents=True)
                (root / 'tests/qtest/g-test-groups.txt').write_text(
                    self.GROUPS, encoding='utf-8')
            if qos:
                (root / sgi_check.QTEST_MESON).parent.mkdir(parents=True,
                                                            exist_ok=True)
                (root / sgi_check.QTEST_MESON).write_text(
                    QOS_MESON, encoding='utf-8')
            for path in changed:
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                if not (root / path).is_file():
                    (root / path).write_text(
                        new_meson if path == sgi_check.QTEST_MESON and
                        new_meson else '', encoding='utf-8')
            with mock.patch.object(sgi_check, 'SOURCE', root), \
                    mock.patch.object(sgi_check, 'output', output), \
                    mock.patch.object(sgi_check, 'merge_base',
                                      return_value=fork), \
                    mock.patch.object(sgi_check.Build, 'registered_tests',
                                      return_value=self.REGISTERED):
                return sgi_check.select_qtests(
                    sgi_check.Build(Path(tmp) / 'build'), base)

    def test_model_code_selects_no_qtest(self):
        self.assertEqual(self.select(['hw/mips/sgi/ip27.c',
                                      'hw/net/xframe.c',
                                      'include/hw/mips/sgi.h']), [])

    def test_an_edited_visws_source_selects_its_i386_test(self):
        self.assertEqual(self.select(['tests/qtest/visws-test.c']),
                         ['qtest-i386/visws-test'])

    def test_two_edited_qtests_select_exactly_those(self):
        self.assertEqual(
            self.select(['tests/qtest/a-test.c', 'tests/qtest/c-test.c',
                         'hw/mips/sgi/ip27.c']),
            ['qtest-mips64/a-test', 'qtest-mips64/c-test'])

    def test_grouped_source_selects_its_groups(self):
        self.assertEqual(
            self.select(['tests/qtest/g-test.c'], groups=True),
            ['qtest-mips64/g-test-one', 'qtest-mips64/g-test-two'])

    def test_groups_file_edit_selects_its_groups(self):
        self.assertEqual(
            self.select(['tests/qtest/g-test-groups.txt'], groups=True),
            ['qtest-mips64/g-test-one', 'qtest-mips64/g-test-two'])

    def test_qos_linked_source_selects_qos_test(self):
        for source in ('q-card-test', 'other-card-test', 'q-9p-test',
                       'nested-a-test', 'nested-b-test'):
            with self.subTest(source=source):
                self.assertEqual(
                    self.select([f'tests/qtest/{source}.c'], qos=True),
                    ['qtest-mips64/qos-test'])

    def test_the_real_meson_build_lists_the_qos_sources(self):
        # A meson.build refactor the parser cannot read would select
        # nothing again, silently.
        sources = sgi_check.qos_sources(
            (SOURCE / sgi_check.QTEST_MESON).read_text(encoding='utf-8'))
        self.assertIn('sgi-divo-test.c', sources)

    def test_source_outside_qos_test_selects_no_qos_test(self):
        self.assertEqual(
            self.select(['tests/qtest/commented-test.c',
                         'tests/qtest/libqos/virtio.c'], qos=True), [])

    def test_qos_source_and_own_test_select_both(self):
        self.assertEqual(
            self.select(['tests/qtest/q-card-test.c',
                         'tests/qtest/a-test.c'], qos=True),
            ['qtest-mips64/a-test', 'qtest-mips64/qos-test'])

    def test_shared_test_code_selects_nothing(self):
        self.assertEqual(self.select(['tests/qtest/libqtest.c',
                                      'tests/qtest/libqtest.h']), [])

    def test_source_the_suite_does_not_register_selects_nothing(self):
        self.assertEqual(self.select(['tests/qtest/other-arch-test.c']), [])

    def test_table_edit_selects_that_test(self):
        new = BASE.replace("'b-test': 120,", "'b-test': 180,")
        self.assertEqual(
            self.select([sgi_check.QTEST_MESON], new_meson=new),
            ['qtest-mips64/b-test'])

    def test_other_meson_edit_selects_nothing(self):
        new = BASE.replace('test(test)', 'test(test, x)')
        self.assertEqual(
            self.select([sgi_check.QTEST_MESON], new_meson=new), [])

    def test_no_base_selects_nothing(self):
        self.assertEqual(self.select(['tests/qtest/a-test.c'], base=None),
                         [])

    def test_no_merge_base_fails(self):
        with self.assertRaises(SystemExit):
            self.select(['tests/qtest/a-test.c'], fork=None)


class FullPart(unittest.TestCase):
    def test_accepted(self):
        for part in ('functional', 'rust', 'qtest-1-of-2', 'qtest-2-of-2',
                     'qtest-3-of-10', 'functional+qtest-1-of-3'):
            self.assertEqual(sgi_check.full_part(part), part)

    def test_rejected(self):
        for part in ('qtest-3-of-2', 'qtest-0-of-2', 'qtest-1', 'qtest',
                     'functional-1', 'qtest-1-of-0', '', 'rust+qtest-1-of-2',
                     'functional+', 'functional+qtest-2-of-3',
                     'functional+qtest-4-of-3', 'qtest-1-of-3+functional',
                     'functional+functional', 'qtest-1-of-2+qtest-2-of-2'):
            with self.assertRaises(argparse.ArgumentTypeError):
                sgi_check.full_part(part)


class ParsePart(unittest.TestCase):
    def test_parts(self):
        for text, want in (('functional', (True, False, None, None)),
                           ('rust', (False, True, None, None)),
                           ('qtest-2-of-3', (False, False, 2, 3)),
                           ('functional+qtest-1-of-3', (True, False, 1, 3))):
            self.assertEqual(sgi_check.parse_part(text), want)


class FullModes(unittest.TestCase):
    def run_full(self, part, thorough=False):
        calls = []
        with mock.patch.object(sgi_check, 'full_functional',
                               lambda build: calls.append('functional')), \
                mock.patch.object(sgi_check, 'full_rust_crates',
                                  lambda build: calls.append('rust')), \
                mock.patch.object(sgi_check, 'full_qtest',
                                  lambda build, i, n, thorough=False:
                                  calls.append((i, n, thorough))):
            sgi_check.full(argparse.Namespace(build=Path('b'), part=part,
                                              thorough=thorough))
        return calls

    def test_each_part_runs_what_it_names(self):
        self.assertEqual(self.run_full('functional'), ['functional'])
        self.assertEqual(self.run_full('rust'), ['rust'])
        self.assertEqual(self.run_full('qtest-3-of-3'), [(3, 3, False)])
        self.assertEqual(self.run_full('functional+qtest-1-of-3'),
                         ['functional', (1, 3, False)])
        self.assertEqual(self.run_full('qtest-1-of-1', thorough=True),
                         [(1, 1, True)])

    def test_no_part_runs_everything(self):
        self.assertEqual(self.run_full(None),
                         ['functional', 'rust', (1, 1, False)])

    def test_thorough_flag_defaults_false_and_sets_true(self):
        with mock.patch.object(sgi_check, 'full_qtest') as qtest, \
                mock.patch.object(sgi_check, 'collect_cores'):
            sgi_check.main(['--build', '/b', 'full', '--part', 'qtest-1-of-1'])
            sgi_check.main(['--build', '/b', 'full', '--part', 'qtest-1-of-1',
                            '--thorough'])
        self.assertEqual(qtest.call_args_list[0].kwargs['thorough'], False)
        self.assertEqual(qtest.call_args_list[1].kwargs['thorough'], True)

    def test_no_rebuild_flag_sets_build_rebuild_false(self):
        with mock.patch.object(sgi_check, 'full_qtest') as qtest, \
                mock.patch.object(sgi_check, 'collect_cores'):
            sgi_check.main(['--build', '/b', 'full', '--part', 'qtest-1-of-1',
                            '--no-rebuild'])
        self.assertFalse(qtest.call_args_list[0].args[0].rebuild)


class FullQtestSetup(unittest.TestCase):
    """full_qtest uses qemu:quick by default and qemu:thorough with --thorough."""

    def run_full_qtest(self, thorough=False, fail_once=False):
        calls = []
        selections = []

        class SetupBuild(FakeBuild):
            def list_meson_tests(self, dest, *selection):
                selections.append(selection)
                dest.write_text('qtest-mips64/a-test\nqtest-ia64/ia64-cpu-test\n'
                                + VISWS_LISTING + (
                                    '' if '--exclude-suite' in selection
                                    else SLOW_VISWS_LISTING),
                                encoding='utf-8')

            def meson_test(self, logbase, args, expect, **kw):
                calls.append((logbase, kw.get('setup')))
                if fail_once and not logbase.endswith('-retry'):
                    logs = self.path / 'meson-logs'
                    logs.mkdir(exist_ok=True)
                    (logs / f'{logbase}.json').write_text(
                        json.dumps({'name': 'qtest-mips64/a-test',
                                    'result': 'TIMEOUT'}) + '\n' +
                        json.dumps({'name': 'qtest-ia64/ia64-cpu-test',
                                    'result': 'OK'}) + '\n' +
                        ''.join(json.dumps({'name': name, 'result': 'OK'}) +
                                '\n' for name in FULL_I386 +
                                sorted(sgi_check.VISWS_SLOW_QTESTS)),
                        encoding='utf-8')
                    raise subprocess.CalledProcessError(1, ['meson'])

        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            sgi_check.full_qtest(SetupBuild(Path(tmp), {}), 1, 1,
                                 thorough=thorough)
        return selections[0], calls

    def test_default_uses_quick_and_excludes_slow_suites(self):
        selection, calls = self.run_full_qtest(thorough=False, fail_once=True)
        self.assertEqual(selection, (
            '--suite', 'qemu:qtest-mips64', '--suite', 'qemu:qtest-ia64',
            '--suite', 'qemu:qtest-i386',
            '--exclude-suite', 'qemu:slow', '--exclude-suite', 'qemu:thorough'))
        self.assertEqual(calls, [('full-qtest-1-of-1', 'qemu:quick'),
                                 ('full-qtest-1-of-1-retry', 'qemu:quick')])

    def test_thorough_keeps_all_suites_and_uses_thorough_setup(self):
        selection, calls = self.run_full_qtest(thorough=True, fail_once=True)
        self.assertEqual(selection, (
            '--suite', 'qemu:qtest-mips64', '--suite', 'qemu:qtest-ia64',
            '--suite', 'qemu:qtest-i386'))
        self.assertEqual(calls, [('full-qtest-1-of-1', 'qemu:thorough'),
                                 ('full-qtest-1-of-1-retry', 'qemu:thorough')])

    def test_no_rebuild_builds_non_default_prerequisites_once(self):
        prereq_names = []

        class NoRebuildBuild(FakeBuild):
            def __init__(self, path):
                super().__init__(path, {})
                self.rebuild = False

            def list_meson_tests(self, dest, *selection):
                dest.write_text('qtest-mips64/a-test\nqtest-ia64/ia64-cpu-test\n'
                                + VISWS_LISTING, encoding='utf-8')

            def test_prerequisites(self, names=(), suites=()):
                prereq_names.append(list(names))
                return ['display-conformance']

            def meson_test(self, logbase, args, expect, **kw):
                if not logbase.endswith('-retry'):
                    logs = self.path / 'meson-logs'
                    logs.mkdir(exist_ok=True)
                    (logs / f'{logbase}.json').write_text(
                        json.dumps({'name': 'qtest-mips64/a-test',
                                    'result': 'TIMEOUT'}) + '\n' +
                        json.dumps({'name': 'qtest-ia64/ia64-cpu-test',
                                    'result': 'OK'}) + '\n' +
                        ''.join(json.dumps({'name': name, 'result': 'OK'}) +
                                '\n' for name in FULL_I386 +
                                sorted(sgi_check.VISWS_SLOW_QTESTS)),
                        encoding='utf-8')
                    raise subprocess.CalledProcessError(1, ['meson'])

        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(io.StringIO()):
            build = NoRebuildBuild(Path(tmp))
            sgi_check.full_qtest(build, 1, 1)
        self.assertEqual(prereq_names, [sorted([
            'qtest-ia64/ia64-cpu-test', 'qtest-mips64/a-test', *FULL_I386])])
        self.assertEqual(build.built, [('display-conformance',)])


class NeedsPassed(unittest.TestCase):
    JOBS = ['full-part']

    def verdict(self, needs, jobs=None):
        env = {'NEEDS': needs if isinstance(needs, str) else
               json.dumps(needs)}
        args = argparse.Namespace(jobs=jobs or self.JOBS)
        with mock.patch.dict(os.environ, env), \
                contextlib.redirect_stdout(io.StringIO()):
            try:
                sgi_check.needs_passed(args)
            except SystemExit as exc:
                return str(exc)
        return None

    def needs(self, result):
        return {'full-part': {'result': result, 'outputs': {}}}

    def test_success_passes(self):
        self.assertIsNone(self.verdict(self.needs('success')))

    def test_every_other_result_fails(self):
        for result in ('failure', 'skipped', 'cancelled', '', None):
            with self.subTest(result=result):
                self.assertIsNotNone(self.verdict(self.needs(result)))

    def test_one_failure_among_several_fails(self):
        needs = {'a': {'result': 'success'}, 'b': {'result': 'failure'}}
        self.assertIn('b (failure)', self.verdict(needs, ['a', 'b']))

    def test_missing_job_fails(self):
        self.assertIn('full-part (missing)', self.verdict({}))
        self.assertIn('full-part (missing)', self.verdict(''))

    def test_malformed_needs_fails(self):
        self.assertIsNotNone(self.verdict('not json'))
        self.assertIsNotNone(self.verdict('[]'))
        self.assertIsNotNone(self.verdict({'full-part': 'success'}))


class FailingStepReported(unittest.TestCase):
    RUN = 'https://forge/o/r/actions/runs/7'

    def status(self, statuses):
        args = argparse.Namespace(run_url=self.RUN)
        text = statuses if isinstance(statuses, str) else json.dumps(statuses)
        with mock.patch('sys.stdin', io.StringIO(text)), \
                contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            try:
                sgi_check.failing_step_reported(args)
            except SystemExit as exc:
                return exc.code
        return None

    def test_this_runs_report_counts(self):
        self.assertEqual(self.status([
            {'context': 'merge-queue/last-run', 'target_url': ''},
            {'context': 'ci/failing-step', 'target_url': self.RUN,
             'description': 'qtest-1-of-2: run this part'}]), 0)

    def test_another_runs_report_does_not(self):
        self.assertEqual(self.status([
            {'context': 'ci/failing-step',
             'target_url': 'https://forge/o/r/actions/runs/6'}]), 1)

    def test_no_statuses(self):
        self.assertEqual(self.status([]), 1)

    def test_unreadable_statuses(self):
        self.assertEqual(self.status('<html>'), 2)
        self.assertEqual(self.status({'message': 'not found'}), 2)


class WindowsMode(unittest.TestCase):
    """windows configures the MinGW build once, then builds the programs."""

    def calls(self, configured):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'run') as run, \
                mock.patch.object(sgi_check, 'check_rust_devices'):
            build = Path(tmp) / 'build-windows'
            if configured:
                build.mkdir()
                (build / 'build.ninja').touch()
            sgi_check.main(['windows', '--dir', str(build)])
            return build, [call.args[0] for call in run.call_args_list]

    def test_fresh_directory_is_configured_then_built(self):
        build, calls = self.calls(configured=False)
        self.assertEqual(len(calls), 2)
        self.assertEqual(calls[0], [sgi_check.SOURCE / 'configure',
                                    *sgi_check.WINDOWS_CONFIGURE_ARGS])
        self.assertIn('--cross-prefix=x86_64-w64-mingw32-', calls[0])
        self.assertIn('--enable-chd', calls[0])
        self.assertEqual(calls[1], ['ninja', '-C', build,
                                    *sgi_check.WINDOWS_TARGETS])
        self.assertIn('qemu-img.exe', calls[1])
        self.assertIn('qemu-system-mips64el.exe', calls[1])
        self.assertIn('qemu-system-ia64.exe', calls[1])
        self.assertIn('qemu-system-i386.exe', calls[1])
        self.assertIn('subprojects/libchdman-rs-0.289.5/chd-fixture.exe',
                      calls[1])

    def test_flags_are_the_release_builds(self):
        flags = json.loads((SOURCE / 'packaging/configure-flags.json')
                           .read_text(encoding='utf-8'))
        for flag in flags['common'] + flags['windows'] + flags['rust']:
            self.assertIn(flag, sgi_check.WINDOWS_CONFIGURE_ARGS)

    def test_the_rust_devices_are_checked_after_the_build(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(sgi_check, 'run'):
            build = Path(tmp) / 'build-windows'
            build.mkdir()
            (build / 'build.ninja').touch()
            (build / 'mips64-softmmu-config-devices.mak').write_text(
                'CONFIG_SGI_GPU_TEST=y\n', encoding='utf-8')
            with self.assertRaises(SystemExit):
                sgi_check.main(['windows', '--dir', str(build)])

    def test_configured_directory_is_only_built(self):
        build, calls = self.calls(configured=True)
        self.assertEqual(calls, [['ninja', '-C', build,
                                  *sgi_check.WINDOWS_TARGETS]])

    def test_stage_copies_the_programs_and_their_dlls(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, stage = Path(tmp) / 'build', Path(tmp) / 'stage'
            for name in sgi_check.WINDOWS_STAGED:
                (build / name).parent.mkdir(parents=True, exist_ok=True)
                (build / name).write_text('exe', encoding='utf-8')
            dll = Path(tmp) / 'a.dll'
            dll.write_text('dll', encoding='utf-8')
            with mock.patch.object(sgi_check, 'mingw_dlls',
                                   return_value=[dll]):
                sgi_check.stage_windows(build, stage)
            self.assertEqual(sorted(p.name for p in stage.iterdir()),
                             ['a.dll', 'display-shm-test.exe',
                              'qemu-system-mips64.exe',
                              'sgi-bic-board-interface-test.exe',
                              'sgi-gpu-test.exe', 'sgi-kona-lend-test.exe',
                              'sgi-mgras-lend-test.exe',
                              'sgi-odyssey-lend-test.exe'])

    def test_cargo_tests_run_on_manifests_that_exist(self):
        seen = []
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exe = root / 't.exe'
            exe.write_text('exe', encoding='utf-8')
            (root / 'subprojects/sgi-engines/crates/sgi-gpu-core').mkdir(
                parents=True)
            (root / 'rust/sgi-gpu').mkdir(parents=True)

            def cargo(argv, **kwargs):
                manifest = Path(argv[argv.index('--manifest-path') + 1])
                seen.append(manifest.relative_to(root))
                self.assertTrue(manifest.parent.is_dir(), manifest)
                return json.dumps({'reason': 'compiler-artifact',
                                   'profile': {'test': True},
                                   'executable': str(exe)})

            stage = root / 'stage'
            stage.mkdir()
            with mock.patch.object(sgi_check, 'SOURCE', root), \
                    mock.patch.object(sgi_check, 'output', cargo), \
                    mock.patch.object(sgi_check, 'mingw_dlls',
                                      return_value=[]):
                sgi_check.stage_cargo_tests(root / 'build', stage)
        self.assertEqual(seen, [
            Path('subprojects/sgi-engines/crates/sgi-gpu-core/Cargo.toml'),
            Path('rust/sgi-gpu/Cargo.toml')])

    def test_the_crates_in_tree_are_the_ones_that_are_not_engines(self):
        for crate in sgi_check.RUST_CRATES:
            self.assertEqual(
                (SOURCE / 'rust' / crate / 'Cargo.toml').is_file(),
                crate != 'sgi-engines', crate)

    def test_sdl2_brings_the_sdl3_it_loads(self):
        def objdump(argv, **kwargs):
            out = 'DLL Name: SDL2.dll' if argv[2].suffix == '.exe' else ''
            return subprocess.CompletedProcess(argv, 0, stdout=out)
        with tempfile.TemporaryDirectory() as tmp:
            for name in ('SDL2.dll', 'SDL3.dll'):
                (Path(tmp) / name).touch()
            with mock.patch.object(sgi_check, 'MINGW_BIN', Path(tmp)), \
                 mock.patch.object(subprocess, 'run', side_effect=objdump):
                dlls = sgi_check.mingw_dlls(Path(tmp) / 'qemu.exe')
            self.assertEqual(sorted(d.name for d in dlls),
                             ['SDL2.dll', 'SDL3.dll'])

    def test_default_directory_is_build_windows(self):
        with mock.patch.object(sgi_check, 'windows') as windows:
            sgi_check.main(['windows'])
        self.assertEqual(windows.call_args.args[0].dir,
                         sgi_check.SOURCE / 'build-windows')


class PinImageScript(unittest.TestCase):
    """runner-setup image and windows hold their image with a container."""

    def pinned(self, mode):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            docker = tmp / 'docker'
            docker.write_text(
                '#!/bin/sh\nprintf "%s\\n" "$*" >> ' f'{tmp}/calls\n'
                'case "$1" in build) echo sha256:img;; '
                'inspect) echo parentid;; esac\n')
            docker.chmod(0o755)
            env = dict(os.environ, PATH=f'{tmp}:{os.environ["PATH"]}',
                       GITHUB_ENV=str(tmp / 'env'), WORKSPACE_VOLUME='v')
            subprocess.run(['bash', str(SOURCE / 'scripts/ci/runner-setup'),
                            mode], cwd=SOURCE, env=env,
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            return [c for c in (tmp / 'calls').read_text().splitlines()
                    if c.startswith('create')]

    def test_the_image_is_pinned_to_the_job(self):
        for mode in ('image', 'windows'):
            with self.subTest(mode=mode):
                [create] = self.pinned(mode)
                self.assertIn('--label ci.parent=parentid', create)
                self.assertTrue(create.endswith('sha256:img true'))


class NightlyOutcome(unittest.TestCase):
    def verdict(self, result, *markers, progress=True):
        env = {'NEEDS': json.dumps({'functional': {'result': result}})}
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.dict(os.environ, env):
            for marker in markers:
                (Path(tmp) / marker).touch()
            # An artifact that was never uploaded leaves no directory.
            args = argparse.Namespace(
                progress=Path(tmp) if progress else Path(tmp) / 'absent')
            with self.assertRaises(SystemExit) as raised:
                sgi_check.nightly_outcome(args)
        return str(raised.exception)

    def test_no_marker_is_did_not_start(self):
        for result in ('failure', 'cancelled'):
            with self.subTest(result=result):
                self.assertIn('time limit', self.verdict(result))
                self.assertIn('did not start',
                              self.verdict(result, progress=False))

    def test_failure_before_the_tests(self):
        got = self.verdict('failure', 'started')
        self.assertIn('before the tests', got)
        self.assertNotIn('did not start', got)

    def test_failure_in_the_tests(self):
        got = self.verdict('failure', 'started', 'tests')
        self.assertIn('in the tests', got)
        self.assertNotIn('did not start', got)

    def test_missing_job_is_did_not_start(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.dict(os.environ, {'NEEDS': '{}'}), \
                self.assertRaises(SystemExit) as raised:
            sgi_check.nightly_outcome(argparse.Namespace(progress=Path(tmp)))
        self.assertIn('did not start', str(raised.exception))


class CoreCollectionTests(unittest.TestCase):
    """A crashed run's cores become a backtrace and a compressed copy."""

    ELF_CORE = b'\x7fELF\x02\x01\x01' + bytes(9) + b'\x04\x00' + bytes(40)

    EVERY_TIME = [(0, 1e12)]

    def collect(self, files, gdb='gdb', ages=None, windows=EVERY_TIME):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name, data in files.items():
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_bytes(data)
                if ages and name in ages:
                    os.utime(root / name, (ages[name], ages[name]))
            with mock.patch.object(sgi_check.shutil, 'which',
                                   return_value=gdb), \
                    mock.patch.object(sgi_check, 'output',
                                      return_value='#0 in abort ()') as out, \
                    contextlib.redirect_stdout(io.StringIO()) as printed:
                sgi_check.collect_cores(root, root / 'build/core-report',
                                        windows)
            self.output, self.printed = out, printed.getvalue()
            self.report = {p.name: p.read_bytes() for p in
                           (root / 'build/core-report').glob('*')}
            return {str(p.relative_to(root)) for p in root.rglob('*')
                    if p.is_file()}, root

    def test_core_is_kept_with_its_backtrace_and_removed_from_the_tree(self):
        files, _ = self.collect({'rust/sgi-gpu/core.7': self.ELF_CORE,
                                 'rust/hw/core/x.rs': b'fn main() {}',
                                 'build/core': b'NOTE' + self.ELF_CORE[4:],
                                 'sgi-assets/core': self.ELF_CORE})
        self.assertEqual(files, {'build/core-report/core-0.txt',
                                 'build/core-report/core-0.gz',
                                 'rust/hw/core/x.rs', 'build/core',
                                 'sgi-assets/core'})

    def test_only_an_elf_core_file_counts(self):
        exe = self.ELF_CORE[:16] + b'\x02\x00' + self.ELF_CORE[18:]
        files, _ = self.collect({'build/core': exe,
                                 'build/core.1': self.ELF_CORE[:10]})
        self.assertEqual(files, {'build/core', 'build/core.1'})

    def test_the_kept_core_is_gzip_and_gdb_gets_every_thread(self):
        self.collect({'build/core.5': self.ELF_CORE})
        self.assertEqual(gzip.decompress(self.report['core-0.gz']),
                         self.ELF_CORE)
        cmd = self.output.call_args.args[0]
        self.assertEqual(cmd[cmd.index('-ex') + 1], 'thread apply all bt')
        self.assertEqual(Path(cmd[-1]).name, 'core.5')

    def test_the_newest_four_of_many_cores_are_kept_and_all_removed(self):
        names = [f'build/core.{n}' for n in range(6)]
        files, _ = self.collect({n: self.ELF_CORE for n in names},
                                ages={n: 1000 + i
                                      for i, n in enumerate(names)})
        self.assertEqual(files, {f'build/core-report/core-{n}.{ext}'
                                 for n in range(4) for ext in ('txt', 'gz')})
        first = self.report['core-0.txt'].decode().splitlines()[0]
        self.assertTrue(first.endswith('build/core.5'), first)
        self.assertTrue(self.report['core-3.txt'].decode()
                        .splitlines()[0].endswith('build/core.2'))

    def test_no_core_prints_the_kernel_pattern(self):
        self.collect({'build/a.log': b'x'})
        self.assertIn('no core file found; kernel core_pattern is',
                      self.printed)

    def test_no_core_leaves_no_report(self):
        files, _ = self.collect({"build/a.log": b"x"})
        self.assertEqual(files, {'build/a.log'})

    def test_a_missing_gdb_still_keeps_the_core(self):
        with mock.patch.object(sgi_check, 'output',
                               side_effect=FileNotFoundError('gdb')):
            files, _ = self.collect({'build/core': self.ELF_CORE}, gdb=None)
        self.assertIn('build/core-report/core-0.gz', files)

    def test_only_cores_written_during_a_failed_test_are_kept(self):
        files, _ = self.collect(
            {'build/core.1': self.ELF_CORE, 'build/core.2': self.ELF_CORE,
             'build/core.3': self.ELF_CORE},
            ages={'build/core.1': 100, 'build/core.2': 5003,
                  'build/core.3': 5100},
            windows=[(4990, 5000)])
        self.assertEqual(files, {'build/core-report/core-0.txt',
                                 'build/core-report/core-0.gz'})
        self.assertTrue(self.report['core-0.txt'].decode()
                        .splitlines()[0].endswith('build/core.2'))

    def test_a_run_with_no_failed_test_keeps_no_core(self):
        files, _ = self.collect({'build/core.1': self.ELF_CORE,
                                 'build/a.log': b'x'}, windows=[])
        self.assertEqual(files, {'build/a.log'})
        self.assertNotIn('core_pattern', self.printed)

    def test_failed_windows_come_from_the_failed_tests_of_every_log(self):
        with tempfile.TemporaryDirectory() as tmp:
            logs = Path(tmp, 'meson-logs')
            logs.mkdir()
            (logs / 'a.json').write_text('\n'.join(json.dumps(e) for e in (
                {'name': 'x', 'result': 'OK', 'starttime': 1.0,
                 'duration': 2.0},
                {'name': 'y', 'result': 'FAIL', 'starttime': 10.0,
                 'duration': 3.0},
                {'name': 'z', 'result': 'FAIL'})), encoding='utf-8')
            (logs / 'b.json').write_text(json.dumps(
                {'name': 'w', 'result': 'TIMEOUT', 'starttime': 50.0,
                 'duration': 5.0}), encoding='utf-8')
            self.assertEqual(sgi_check.failed_windows(Path(tmp)),
                             [(10.0, 13.0), (50.0, 55.0)])

    def test_a_passing_run_deletes_every_core(self):
        for mode in ('smoke', 'full'):
            with self.subTest(mode=mode), \
                    mock.patch.object(sgi_check, mode), \
                    mock.patch.object(sgi_check, 'collect_cores') as collect:
                sgi_check.main(['--build', '/nonexistent', mode])
                collect.assert_called_once_with(
                    sgi_check.SOURCE,
                    Path('/nonexistent') / sgi_check.CORE_REPORT, [])

    def test_a_failed_smoke_or_full_run_collects_cores(self):
        for mode in ('smoke', 'full'):
            with self.subTest(mode=mode), \
                    mock.patch.object(sgi_check, mode,
                                      side_effect=SystemExit(1)), \
                    mock.patch.object(sgi_check, 'collect_cores') as collect:
                with self.assertRaises(SystemExit):
                    sgi_check.main(['--build', '/nonexistent', mode])
                collect.assert_called_once()

    def test_a_collection_error_does_not_hide_the_failure(self):
        with mock.patch.object(sgi_check, 'smoke',
                               side_effect=SystemExit('the real failure')), \
                mock.patch.object(sgi_check, 'collect_cores',
                                  side_effect=OSError('disk full')), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            with self.assertRaisesRegex(SystemExit, 'the real failure'):
                sgi_check.main(['--build', '/nonexistent', 'smoke'])
        self.assertIn('could not keep the core files: disk full',
                      out.getvalue())

    def test_a_failed_build_does_not(self):
        with mock.patch.object(sgi_check, 'build',
                               side_effect=SystemExit(1)), \
                mock.patch.object(sgi_check, 'collect_cores') as collect:
            with self.assertRaises(SystemExit):
                sgi_check.main(['build'])
        collect.assert_not_called()


class RunnerSetupCacheScript(unittest.TestCase):
    """runner-setup mounts persistent Cargo and ccache volumes."""

    def docker_runs(self, *args, extra_env=None):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            docker = tmp / 'docker'
            docker.write_text(
                '#!/bin/sh\nprintf "%s\\0" "$*" >> ' f'{tmp}/calls\n'
                'case "$1" in\n'
                '  build) echo sha256:img;;\n'
                '  inspect)\n'
                '    case "$*" in\n'
                '      *Created*) date -u +%Y-%m-%dT%H:%M:%SZ;;\n'
                '      *) echo parentid;;\n'
                '    esac;;\n'
                'esac\n')
            docker.chmod(0o755)
            env = dict(os.environ, PATH=f'{tmp}:{os.environ["PATH"]}',
                       WORKSPACE_VOLUME='v', IMAGE_ID='sha256:img')
            if extra_env:
                env.update(extra_env)
            subprocess.run(['bash', str(SOURCE / 'scripts/ci/runner-setup'),
                            *args], cwd=SOURCE, env=env, check=True,
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            return [c for c in (tmp / 'calls').read_text().split('\0')
                    if c.startswith('run ')]

    def test_build_mounts_cargo_cache_and_12g_ccache(self):
        [run] = self.docker_runs('build')
        self.assertIn('-v qemu-ci-ccache:/ccache', run)
        self.assertIn('-e CCACHE_MAXSIZE=12G', run)
        self.assertIn('-v qemu-ci-cargo:/cargo-cache', run)
        self.assertIn('-e CARGO_HOME=/cargo-cache/home', run)
        self.assertIn('/cargo-cache/dsp56300', run)

    def test_windows_mounts_win_ccache_and_cargo_cache(self):
        [run] = self.docker_runs('windows')
        self.assertIn('-v qemu-ci-ccache-win:/ccache-win', run)
        self.assertIn('-e CCACHE_MAXSIZE=12G', run)
        self.assertIn('-v qemu-ci-cargo:/cargo-cache', run)
        self.assertIn('-e CARGO_HOME=/cargo-cache/home', run)
        self.assertIn('command -v ccache', run)

    def test_run_tests_mounts_cargo_cache(self):
        [run] = self.docker_runs('run-tests', 'sha256:img', 'true')
        self.assertIn('-v qemu-ci-cargo:/cargo-cache', run)
        self.assertIn('-e CARGO_HOME=/cargo-cache/home', run)

    def test_run_tests_declares_kvm_unavailable(self):
        [run] = self.docker_runs('run-tests', 'sha256:img', 'true')
        self.assertRegex(run, r'QEMU_TEST_UNAVAILABLE=\S*\bKVM\b')

    def test_build_with_scripts_fetches_engines_first(self):
        runs = self.docker_runs('build', extra_env={'WITH_SCRIPTS': '1'})
        self.assertEqual(len(runs), 3)
        self.assertIn('meson subprojects download sgi-engines origami-display',
                      runs[0])
        scripts = [r for r in runs[1:] if 'sgi-check scripts' in r]
        self.assertEqual(len(scripts), 1)
        self.assertIn('-v qemu-ci-cargo:/cargo-cache', scripts[0])
        self.assertIn('-e CARGO_HOME=/cargo-cache/home', scripts[0])
        self.assertTrue(any('sgi-check build' in r for r in runs[1:]))


class NeedsBuild(unittest.TestCase):
    """Docs-only and scripts-only PRs skip the QEMU C and Windows builds."""

    def test_docs_and_non_build_scripts_need_no_build(self):
        for path in ('docs/system/mips/sgi/hardware/bic.rst',
                     'docs/system/i386/sgi/piix4.rst',
                     'scripts/ci/sgi-docs-lint.py',
                     'scripts/ci/sgi-license-check.py',
                     'scripts/sgi_model/schema.py',
                     'scripts/tests/test_sgi_docs_lint.py',
                     'scripts/check-qtest-registered.py',
                     'README.md',
                     'LICENSE'):
            with self.subTest(path=path):
                self.assertFalse(sgi_check.path_needs_build(path))

    def test_register_table_docs_and_compiled_paths_need_a_build(self):
        for path in ('docs/system/mips/sgi/hardware/heart.rst',
                     'scripts/ci/sgi-register-tables.py',
                     'scripts/ci/runner-setup',
                     'scripts/ci/sgi-check',
                     'scripts/rust/build_staticlib.sh',
                     'scripts/sgi-machines-embed.py',
                     'scripts/sgi_model/catalogue.py',
                     'docs/meson.build',
                     'hw/mips/sgi/ip27.c',
                     'rust/sgi-gpu/src/lib.rs',
                     'tests/qtest/sgi-heart-test.c',
                     'packaging/configure-flags.json',
                     'meson.build',
                     'configure'):
            with self.subTest(path=path):
                self.assertTrue(sgi_check.path_needs_build(path))

    def test_diff_needs_build_and_cli_output(self):
        def run_cli(changed, base='abc', fork='fork'):
            out = io.StringIO()
            with mock.patch.object(sgi_check, 'merge_base',
                                   return_value=fork), \
                    mock.patch.object(sgi_check, 'output',
                                      return_value='\n'.join(changed) + '\n'), \
                    contextlib.redirect_stdout(out):
                sgi_check.main(['needs-build', '--base', base]
                               if base else ['needs-build'])
            return out.getvalue().strip()

        self.assertEqual(run_cli(['docs/system/mips/sgi/hardware/bic.rst',
                                  'scripts/tests/test_sgi_docs_lint.py']),
                         'false')
        self.assertEqual(run_cli(['docs/system/mips/sgi/hardware/bic.rst',
                                  'hw/mips/sgi/ip27.c']), 'true')
        self.assertEqual(run_cli(['docs/system/mips/sgi/hardware/heart.rst']),
                         'true')
        self.assertEqual(run_cli(['docs/system/mips/sgi/hardware/bic.rst'],
                                 fork=None), 'true')
        self.assertEqual(run_cli(['docs/system/mips/sgi/hardware/bic.rst'],
                                 base=None), 'true')

    def test_needs_windows_tests_paths_and_cli(self):
        for path in ('ui/display-shm.c',
                     'include/ui/display-shm.h',
                     'tests/qtest/display-shm-test.c',
                     'tests/qtest/sgi-gpu-test.c',
                     'tests/qtest/sgi-odyssey-lend-test.c',
                     'rust/hw/display/sgi-gpu/src/lib.rs',
                     'subprojects/foo/bar',
                     'scripts/rust/rustc_args.py',
                     'meson.build',
                     'scripts/ci/sgi-check',
                     'tests/docker/dockerfiles/fedora-win64-cross-sgi.docker',
                     '.github/workflows/build.yml'):
            with self.subTest(path=path):
                self.assertTrue(sgi_check.path_needs_windows_tests(path))
        for path in ('hw/mips/sgi/ip27.c',
                     'tests/qtest/sgi-heart-test.c',
                     'docs/system/mips/sgi/hardware/bic.rst'):
            with self.subTest(path=path):
                self.assertFalse(sgi_check.path_needs_windows_tests(path))

        out = io.StringIO()
        with mock.patch.object(sgi_check, 'merge_base', return_value='fork'), \
                mock.patch.object(sgi_check, 'output',
                                  return_value='hw/mips/sgi/ip27.c\n'), \
                contextlib.redirect_stdout(out):
            sgi_check.main(['needs-windows-tests', '--base', 'abc'])
        self.assertEqual(out.getvalue().strip(), 'false')

        out = io.StringIO()
        with mock.patch.object(sgi_check, 'merge_base', return_value='fork'), \
                mock.patch.object(sgi_check, 'output',
                                  return_value='rust/sgi-gpu/src/lib.rs\n'), \
                contextlib.redirect_stdout(out):
            sgi_check.main(['needs-windows-tests', '--base', 'abc'])
        self.assertEqual(out.getvalue().strip(), 'true')

    def test_needs_debug_tcg_paths_and_cli(self):
        for path in ('tcg/tcg.c',
                     'target/mips/tcg/translate.c',
                     'accel/tcg/cpu-exec.c',
                     'include/tcg/tcg.h'):
            with self.subTest(path=path):
                self.assertTrue(sgi_check.path_needs_debug_tcg(path))
        for path in ('hw/mips/sgi/ip27.c',
                     'accel/kvm/kvm-all.c',
                     'include/hw/mips/sgi.h',
                     'tests/qtest/sgi-heart-test.c'):
            with self.subTest(path=path):
                self.assertFalse(sgi_check.path_needs_debug_tcg(path))

        def run_cli(changed, base='abc', fork='fork'):
            out = io.StringIO()
            with mock.patch.object(sgi_check, 'merge_base',
                                   return_value=fork), \
                    mock.patch.object(sgi_check, 'output',
                                      return_value='\n'.join(changed) + '\n'), \
                    contextlib.redirect_stdout(out):
                sgi_check.main(['needs-debug-tcg', '--base', base]
                               if base else ['needs-debug-tcg'])
            return out.getvalue().strip()

        self.assertEqual(run_cli(['hw/mips/sgi/ip27.c']), 'false')
        self.assertEqual(run_cli(['target/mips/tcg/translate.c']), 'true')
        self.assertEqual(run_cli(['tcg/tcg.c'], base=None), 'false')
        self.assertEqual(run_cli(['hw/mips/sgi/ip27.c'], fork=None), 'true')


class FullQtestRetry(unittest.TestCase):
    """A full qtest shard retries 1-2 failed tests once."""

    TESTS = ['qtest-mips64/a-test', 'qtest-mips64/b-test',
             'qtest-mips64/c-test', 'qtest-ia64/ia64-cpu-test', *FULL_I386]

    def run_shard(self, initial_entries, retry_rc=0):
        calls = []
        out = io.StringIO()

        class RetryBuild(FakeBuild):
            def list_meson_tests(self, dest, *selection):
                dest.write_text('\n'.join(FullQtestRetry.TESTS) + '\n',
                                encoding='utf-8')

            def meson_test(self, logbase, args, expect, **kw):
                calls.append((logbase, list(args)))
                if not logbase.endswith('-retry'):
                    logs = self.path / 'meson-logs'
                    logs.mkdir(exist_ok=True)
                    (logs / f'{logbase}-qemu_thorough.json').write_text(
                        '\n'.join(json.dumps(e) for e in initial_entries)
                        + '\n', encoding='utf-8')
                    (self.path / sgi_check.FAILING_TESTS_FILE).write_text(
                        'initial failure\n', encoding='utf-8')
                    raise subprocess.CalledProcessError(1, ['meson'])
                if retry_rc:
                    (self.path / sgi_check.FAILING_TESTS_FILE).write_text(
                        'retry failure\n', encoding='utf-8')
                    raise subprocess.CalledProcessError(retry_rc, ['meson'])

        with tempfile.TemporaryDirectory() as tmp, \
                contextlib.redirect_stdout(out):
            build = RetryBuild(Path(tmp), {})
            error = None
            try:
                sgi_check.full_qtest(build, 1, 1)
            except subprocess.CalledProcessError as exc:
                error = exc
            flakes_path = Path(tmp) / sgi_check.RECOVERED_FLAKES_FILE
            flakes = (flakes_path.read_text(encoding='utf-8').splitlines()
                      if flakes_path.exists() else None)
            failing_path = Path(tmp) / sgi_check.FAILING_TESTS_FILE
            failing = (failing_path.read_text(encoding='utf-8')
                       if failing_path.exists() else None)
        return calls, out.getvalue(), error, flakes, failing

    def entries(self, failed_names, omitted=()):
        return [{'name': name,
                 'result': 'TIMEOUT' if name in failed_names else 'OK'}
                for name in self.TESTS if name not in omitted]

    def test_single_failed_test_recovers_on_retry(self):
        calls, out, error, flakes, failing = self.run_shard(
            self.entries(['qtest-mips64/b-test']))
        self.assertIsNone(error)
        self.assertEqual(len(calls), 2)
        self.assertEqual(calls[1], ('full-qtest-1-of-1-retry',
                                    ['qtest-mips64/b-test']))
        self.assertIn('FLAKE RECOVERED: qtest-mips64/b-test', out)
        self.assertEqual(flakes, ['qtest-mips64/b-test'])
        self.assertIsNone(failing)

    def test_two_failed_tests_recover_on_retry(self):
        failed = ['qtest-mips64/a-test', 'qtest-mips64/c-test']
        calls, out, error, flakes, _ = self.run_shard(self.entries(failed))
        self.assertIsNone(error)
        self.assertEqual(calls[1][1], failed)
        self.assertEqual(flakes, failed)
        for name in failed:
            self.assertIn(f'FLAKE RECOVERED: {name}', out)

    def test_persistent_failure_still_fails(self):
        calls, out, error, flakes, failing = self.run_shard(
            self.entries(['qtest-mips64/b-test']), retry_rc=2)
        self.assertIsNotNone(error)
        self.assertEqual(len(calls), 2)
        self.assertNotIn('FLAKE RECOVERED', out)
        self.assertIsNone(flakes)
        self.assertEqual(failing, 'retry failure\n')

    def test_three_failures_are_not_retried(self):
        failed = ['qtest-mips64/a-test', 'qtest-mips64/b-test',
                  'qtest-mips64/c-test']
        calls, out, error, flakes, failing = self.run_shard(
            self.entries(failed))
        self.assertIsNotNone(error)
        self.assertEqual(len(calls), 1)
        self.assertIsNone(flakes)
        self.assertEqual(failing, 'initial failure\n')

    def test_incomplete_shard_is_not_retried(self):
        calls, _, error, flakes, _ = self.run_shard(
            self.entries(['qtest-mips64/a-test'],
                         omitted=['qtest-mips64/c-test']))
        self.assertIsNotNone(error)
        self.assertEqual(len(calls), 1)
        self.assertIsNone(flakes)

    def test_empty_json_log_is_not_retried(self):
        calls, _, error, flakes, _ = self.run_shard([])
        self.assertIsNotNone(error)
        self.assertEqual(len(calls), 1)
        self.assertIsNone(flakes)


class DocsAndScriptsMode(unittest.TestCase):
    def test_docs_runs_checks_concurrently_and_passes_parallel_sphinx(self):
        ran = []
        concurrent = []
        with mock.patch.object(sgi_check, 'run_scripts',
                               lambda cmds: concurrent.append(cmds)), \
                mock.patch.object(sgi_check, 'run',
                                  lambda cmd: ran.append(cmd)), \
                mock.patch.object(os, 'cpu_count', return_value=16):
            sgi_check.main(['docs', '--python', '/usr/bin/python3'])
        self.assertEqual(len(concurrent), 1)
        self.assertEqual([label for label, _ in concurrent[0]],
                         [label for label, _ in sgi_check.DOCS_CHECKS])
        self.assertEqual(len(ran), 1)
        self.assertIn('-j', ran[0])
        self.assertEqual(ran[0][ran[0].index('-j') + 1], '4')

    def test_scripts_schedules_docs_sphinx_only_and_checks_concurrently(self):
        scheduled = []
        with mock.patch.object(sgi_check, 'run_scripts',
                               lambda cmds: scheduled.extend(cmds)):
            sgi_check.main(['scripts', '--python', '/usr/bin/python3'])
        by_label = dict(scheduled)
        self.assertIn('--sphinx-only', by_label['docs'])
        labels = [label for label, _ in scheduled]
        self.assertLess(labels.index('rust-licences'), len(labels) // 2)
        for label, script in sgi_check.DOCS_CHECKS:
            self.assertEqual(by_label[label],
                             [Path('/usr/bin/python3'), '-B',
                              sgi_check.SOURCE / script])


class UnlistedScriptTests(unittest.TestCase):
    def test_the_tree_lists_every_script_test(self):
        self.assertEqual(sgi_check.unlisted_script_tests(), [])

    def test_a_file_in_no_suite_list_is_named_and_fails_the_scripts_mode(self):
        with tempfile.TemporaryDirectory() as d:
            tests = Path(d, 'scripts/tests')
            tests.mkdir(parents=True)
            for name in ('test_sgi_model_generator.py',
                         'test_forgotten.py', 'helper.py'):
                (tests / name).touch()
            self.assertEqual(sgi_check.unlisted_script_tests(Path(d)),
                             ['scripts/tests/test_forgotten.py'])
        with mock.patch.object(sgi_check, 'unlisted_script_tests',
                               return_value=['scripts/tests/test_x.py']), \
                mock.patch.object(sgi_check, 'run_scripts') as run_scripts, \
                self.assertRaises(SystemExit) as raised:
            sgi_check.main(['scripts', '--python', '/usr/bin/python3'])
        self.assertIn('scripts/tests/test_x.py', raised.exception.code)
        run_scripts.assert_not_called()


class DisplayConformanceScript(unittest.TestCase):
    """tests/qtest/display-shm-conformance.sh against stand-in QEMU and suite."""

    # The stand-in QEMU binds the device's socket path, then idles.
    QEMU = (
        '#!/bin/sh\n'
        'for a in "$@"; do case $a in display-shm,path=*)\n'
        '    p=${a#display-shm,path=}; p=${p%%,*};; esac; done\n'
        'exec python3 -c "import socket,sys,time;'
        's=socket.socket(socket.AF_UNIX);s.bind(sys.argv[1]);time.sleep(30)"'
        ' "$p"\n')

    def run_script(self, suite_body):
        with tempfile.TemporaryDirectory() as d:
            qemu, suite = Path(d, 'qemu'), Path(d, 'suite')
            qemu.write_text(self.QEMU)
            suite.write_text('#!/bin/sh\n' + suite_body)
            qemu.chmod(0o755)
            suite.chmod(0o755)
            return subprocess.run(
                ['sh', str(SOURCE / 'tests/qtest/display-shm-conformance.sh'),
                 str(qemu), str(suite)], capture_output=True, text=True,
                timeout=60)

    def test_a_failing_suite_fails_the_script(self):
        r = self.run_script('echo "FAIL row 1"\nexit 1\n')
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn('FAIL row 1', r.stdout)

    def test_a_passing_suite_passes_the_script(self):
        r = self.run_script('echo "SKIP row 2"\necho "PASS row 1"\nexit 0\n')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('skipped: 1', r.stdout)


if __name__ == '__main__':
    unittest.main()
