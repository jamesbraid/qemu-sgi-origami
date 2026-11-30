#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check scripts/ci/sgi-regs-check.py on synthetic trees and this one."""

import hashlib
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

CHECKER_PATH = Path(__file__).parents[1] / 'ci' / 'sgi-regs-check.py'
spec = importlib.util.spec_from_file_location('sgi_regs_check', CHECKER_PATH)
checker = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = checker
spec.loader.exec_module(checker)

HEADER = ('/* SPDX-License-Identifier: BSD-3-Clause */\n'
          '#include "hw/core/registerfields.h"\n'
          'REG32(CRIME_ID, 0x0)\n')
CRIME = 'hw/mips/sgi/regs/crime.h'
GBE = 'include/hw/display/sgi/gbe-regs.h'
COMMIT = '0123456789abcdef0123456789abcdef01234567'
BASE_FILES = {'hw/mips/sgi/models/LICENSE': 'x\n'}
# Split so the licence check does not read this file's own literal as a tag.
LOCK_HEAD = '# SPDX-License-' 'Identifier: BSD-3-Clause\n'


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def row(copy, text, commit=COMMIT, tag='qemu-o2-regs-20261127',
        source='generated/qemu/x.h', digest=None, repository='crime'):
    return (f'{copy} {repository} {commit} {tag} {source} '
            f'{digest or sha(text)}\n')


class SgiRegsCheck(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / 'qemu'
        self.root.mkdir()

    def tree(self, copies, lock=None, listed=None):
        """Write copies ({path: text}), a lock (default: one good row per
        copy) and the licence list (default: the copies and the lock)."""
        for name, text in copies.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding='utf-8')
        if lock is None:
            lock = ''.join(row(n, t) for n, t in copies.items())
        (self.root / checker.LOCK).parent.mkdir(parents=True, exist_ok=True)
        (self.root / checker.LOCK).write_text(LOCK_HEAD + lock,
                                              encoding='utf-8')
        if listed is None:
            listed = [*copies, checker.LOCK]
        (self.root / 'LICENSE.origami.paths').write_text(
            ''.join(f'{n}\n' for n in listed), encoding='utf-8')

    def findings(self):
        return dict(checker.check(self.root))

    def test_empty_lock(self):
        self.tree({})
        self.assertEqual(self.findings(), {})

    def test_clean_tree(self):
        self.tree({CRIME: HEADER, GBE: HEADER})
        self.assertEqual(self.findings(), {})

    def test_changed_copy(self):
        self.tree({CRIME: HEADER})
        (self.root / CRIME).write_text(HEADER + 'REG32(X, 4)\n')
        found = self.findings()
        self.assertEqual(list(found), [CRIME])
        self.assertIn('sha256', found[CRIME])

    def test_missing_copy(self):
        self.tree({CRIME: HEADER})
        (self.root / CRIME).unlink()
        self.assertIn('does not exist', self.findings()[CRIME])

    def test_unlisted_file_in_regs_directory(self):
        self.tree({CRIME: HEADER})
        (self.root / 'hw/mips/sgi/regs/extra.h').write_text(HEADER)
        found = self.findings()
        self.assertEqual(list(found), ['hw/mips/sgi/regs/extra.h'])
        self.assertIn('no row', found['hw/mips/sgi/regs/extra.h'])

    def test_unlisted_gbe_copy(self):
        self.tree({CRIME: HEADER})
        (self.root / GBE).parent.mkdir(parents=True)
        (self.root / GBE).write_text(HEADER)
        self.assertIn('no row', self.findings()[GBE])

    def test_other_header_next_to_gbe_copy_is_not_a_register_copy(self):
        self.tree({CRIME: HEADER})
        other = self.root / 'include/hw/display/sgi/other.h'
        other.parent.mkdir(parents=True)
        other.write_text(HEADER)
        self.assertNotIn('include/hw/display/sgi/other.h', self.findings())

    def test_copy_not_in_licence_list(self):
        self.tree({CRIME: HEADER}, listed=[checker.LOCK])
        self.assertIn('not listed', self.findings()[CRIME])

    def test_copy_without_spdx_line(self):
        text = HEADER.split('\n', 1)[1]
        self.tree({CRIME: text})
        self.assertIn('no SPDX', self.findings()[CRIME])

    def test_copy_with_another_licence(self):
        text = HEADER.replace('BSD-3-Clause', 'GPL-2.0-or-later')
        self.tree({CRIME: text})
        self.assertIn('GPL-2.0-or-later', self.findings()[CRIME])

    def test_malformed_rows(self):
        bad = {
            'too few': f'{CRIME} crime {COMMIT}\n',
            'short commit': row(CRIME, HEADER, commit='92a0517c'),
            'upper-case digest': row(CRIME, HEADER,
                                     digest=sha(HEADER).upper()),
            'outside the register directories':
                row('hw/mips/sgi/crime.h', HEADER),
            'parent component': row('hw/mips/sgi/regs/../../../README.md',
                                    HEADER),
        }
        for name, lock in bad.items():
            with self.subTest(name):
                self.tree({CRIME: HEADER}, lock=lock)
                found = checker.check(self.root)
                self.assertTrue(any(p.startswith(checker.LOCK)
                                    for p, _ in found), found)

    def test_dot_dot_is_not_a_register_copy_path(self):
        self.assertTrue(checker.is_copy_path(CRIME))
        self.assertFalse(checker.is_copy_path(
            'hw/mips/sgi/regs/../../../README.md'))
        self.assertFalse(checker.is_copy_path('hw/mips/sgi/regs/../x.h'))

    def test_duplicate_row(self):
        self.tree({CRIME: HEADER},
                  lock=row(CRIME, HEADER) + row(CRIME, HEADER))
        found = checker.check(self.root)
        self.assertEqual(len(found), 1)
        self.assertIn('more than one row', found[0][1])

    def test_comments_and_blank_lines(self):
        self.tree({CRIME: HEADER},
                  lock='\n# note\n\n' + row(CRIME, HEADER))
        self.assertEqual(self.findings(), {})

    def test_this_tree(self):
        self.assertEqual(checker.check(checker.SOURCE), [])


@unittest.skipUnless(shutil.which('git'), 'needs git')
class SgiRegsVerify(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.root = self.dir / 'qemu'
        (self.root / 'hw/mips/sgi/regs').mkdir(parents=True)
        self.env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull,
                        GIT_CONFIG_SYSTEM=os.devnull,
                        GIT_AUTHOR_NAME='t', GIT_AUTHOR_EMAIL='t@example.com',
                        GIT_COMMITTER_NAME='t',
                        GIT_COMMITTER_EMAIL='t@example.com')

    def git(self, repo, *args):
        done = subprocess.run(['git', '-C', str(repo), *args], check=True,
                              capture_output=True, text=True, env=self.env)
        return done.stdout.strip()

    def re_repo(self, name, text, tag='qemu-o2-regs-20261127'):
        """Make an RE checkout holding text as generated/qemu/x.h; return
        its path and commit."""
        repo = self.dir / name
        (repo / 'generated/qemu').mkdir(parents=True)
        (repo / 'generated/qemu/x.h').write_text(text)
        self.git(repo, 'init', '-q')
        self.git(repo, 'add', '.')
        self.git(repo, 'commit', '-q', '-m', 'x')
        if tag:
            self.git(repo, 'tag', tag)
        return repo, self.git(repo, 'rev-parse', 'HEAD')

    def lock(self, rows):
        (self.root / checker.LOCK).write_text(LOCK_HEAD + ''.join(rows))

    def copy(self, name, text):
        (self.root / name).parent.mkdir(parents=True, exist_ok=True)
        (self.root / name).write_text(text)

    def verify(self, **repos):
        return dict(checker.verify(self.root, repos))

    def test_matching_copy(self):
        repo, commit = self.re_repo('crime', HEADER)
        self.copy(CRIME, HEADER)
        self.lock([row(CRIME, HEADER, commit=commit)])
        self.assertEqual(self.verify(crime=repo), {})

    def test_copy_differs_from_pinned_commit(self):
        repo, commit = self.re_repo('crime', HEADER)
        edited = HEADER + 'REG32(X, 4)\n'
        self.copy(CRIME, edited)
        self.lock([row(CRIME, edited, commit=commit)])
        self.assertIn('differs', self.verify(crime=repo)[CRIME])

    def test_commit_not_in_checkout(self):
        repo, _ = self.re_repo('crime', HEADER)
        self.copy(CRIME, HEADER)
        self.lock([row(CRIME, HEADER)])
        self.assertIn('not in the checkout', self.verify(crime=repo)[CRIME])

    def test_source_not_at_commit(self):
        repo, commit = self.re_repo('crime', HEADER)
        self.copy(CRIME, HEADER)
        self.lock([row(CRIME, HEADER, commit=commit, source='gone.h')])
        self.assertIn('not in the checkout', self.verify(crime=repo)[CRIME])

    def test_tag_missing_or_elsewhere(self):
        repo, commit = self.re_repo('crime', HEADER, tag=None)
        self.copy(CRIME, HEADER)
        self.lock([row(CRIME, HEADER, commit=commit)])
        self.assertIn('tag', self.verify(crime=repo)[CRIME])
        (repo / 'generated/qemu/y.h').write_text('y\n')
        self.git(repo, 'add', '.')
        self.git(repo, 'commit', '-q', '-m', 'y')
        self.git(repo, 'tag', 'qemu-o2-regs-20261127')
        self.assertIn('tag', self.verify(crime=repo)[CRIME])

    def test_two_repositories(self):
        crime, crime_commit = self.re_repo('crime', HEADER)
        chips_text = HEADER.replace('CRIME', 'MACE')
        chips, chips_commit = self.re_repo('chips', chips_text)
        self.copy(CRIME, HEADER)
        self.copy('hw/mips/sgi/regs/mace.h', chips_text)
        self.lock([row(CRIME, HEADER, commit=crime_commit),
                   row('hw/mips/sgi/regs/mace.h', chips_text,
                       commit=chips_commit, repository='chips')])
        self.assertEqual(self.verify(crime=crime, chips=chips), {})

    def test_repository_without_a_checkout(self):
        crime, commit = self.re_repo('crime', HEADER)
        self.copy(CRIME, HEADER)
        self.lock([row(CRIME, HEADER, commit=commit, repository='chips')])
        self.assertIn('no --verify checkout for repository chips',
                      self.verify(crime=crime)[CRIME])

    def test_commit_in_the_wrong_repository(self):
        crime, _ = self.re_repo('crime', HEADER)
        chips, commit = self.re_repo('chips', HEADER + 'REG32(X, 4)\n')
        self.copy(CRIME, HEADER)
        self.lock([row(CRIME, HEADER, commit=commit, repository='crime')])
        self.assertIn('not in the checkout', self.verify(crime=crime,
                                                         chips=chips)[CRIME])


if __name__ == '__main__':
    unittest.main()
