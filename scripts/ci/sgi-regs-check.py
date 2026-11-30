#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check the committed copies of register headers generated from RE data.

hw/mips/sgi/re-regs.lock has one row per copy:

    copy  repository  commit  tag  source  sha256

where source is the generated file's path in the repository at commit. This
reports, one "file: message" line each:

  - a copy whose SHA-256 differs from its row, or that is missing,
  - a file under the register directories that has no row,
  - a copy that LICENSE.origami.paths omits or that
    scripts/ci/sgi-license-check.py rejects,
  - a malformed or duplicated row.

With --verify REPOSITORY=CHECKOUT (once per RE repository, REPOSITORY being
the row's repository field), which CI cannot run, it also compares each
copy byte for byte with its source at the pinned commit in that checkout and
checks that the tag names that commit. A row naming a repository with no
checkout fails. CI cannot catch a copy edited together with its row's hash,
so a reviewer runs this and records the result. Exits 1 if it reports
anything.
"""

import argparse
import hashlib
import importlib.util
import re
import subprocess
import sys
from pathlib import Path


SOURCE = Path(__file__).resolve().parents[2]
LOCK = 'hw/mips/sgi/re-regs.lock'
# Every file below a directory, and each named file, must have a row.
COPY_DIRS = ('hw/mips/sgi/regs',)
COPY_FILES = ('include/hw/display/sgi/gbe-regs.h',)
FIELDS = ('copy', 'repository', 'commit', 'tag', 'source', 'sha256')
COMMIT = re.compile(r'[0-9a-f]{40}\Z')
DIGEST = re.compile(r'[0-9a-f]{64}\Z')


def load_license_check():
    path = Path(__file__).with_name('sgi-license-check.py')
    spec = importlib.util.spec_from_file_location('sgi_license_check', path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def is_copy_path(path):
    return '..' not in path.split('/') and (
        path in COPY_FILES or any(path.startswith(d + '/')
                                  for d in COPY_DIRS))


def read_lock(root):
    """Return (rows, findings): the rows as dicts and the malformed ones."""
    rows, findings, seen = [], [], set()
    text = (Path(root) / LOCK).read_text(encoding='utf-8')
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        where = f'{LOCK}:{number}'
        words = line.split()
        if len(words) != len(FIELDS):
            findings.append((where, f'has {len(words)} fields, expected '
                                    f'{len(FIELDS)}: ' + ' '.join(FIELDS)))
            continue
        row = dict(zip(FIELDS, words))
        row['line'] = where
        if not is_copy_path(row['copy']):
            findings.append((where, f"{row['copy']} is not under "
                                    f"{', '.join(COPY_DIRS + COPY_FILES)}"))
        elif row['copy'] in seen:
            findings.append((where, f"{row['copy']} has more than one row"))
        elif not COMMIT.match(row['commit']):
            findings.append((where, 'commit must be 40 lower-case hex '
                                    'digits'))
        elif not DIGEST.match(row['sha256']):
            findings.append((where, 'sha256 must be 64 lower-case hex '
                                    'digits'))
        else:
            seen.add(row['copy'])
            rows.append(row)
    return rows, findings


def copies_on_disk(root):
    root = Path(root)
    found = {f for f in COPY_FILES if (root / f).is_file()}
    for d in COPY_DIRS:
        if (root / d).is_dir():
            found |= {p.relative_to(root).as_posix()
                      for p in (root / d).rglob('*') if p.is_file()}
    return found


def check(root):
    root = Path(root)
    rows, findings = read_lock(root)
    licence = load_license_check()
    from_licence = dict(licence.check(root))
    listed = set(licence.listed_paths(root))
    for row in rows:
        copy = row['copy']
        path = root / copy
        if not path.is_file():
            findings.append((copy, f"listed at {row['line']} but does not "
                                   'exist'))
            continue
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        if digest != row['sha256']:
            findings.append((copy, f"sha256 is {digest}, the lock row at "
                                   f"{row['line']} says {row['sha256']}"))
        if copy in from_licence:
            findings.append((copy, from_licence[copy]))
        elif copy not in listed:
            findings.append((copy, 'is not listed in '
                                   f'{licence.LIST}'))
    locked = {row['copy'] for row in rows}
    for copy in sorted(copies_on_disk(root) - locked):
        findings.append((copy, f'has no row in {LOCK}'))
    return findings


def git(checkout, *args):
    return subprocess.run(['git', '-C', str(checkout), *args],
                          capture_output=True)


def verify(root, checkouts):
    """Compare each copy with its source at the pinned commit; checkouts
    maps a repository name to its checkout."""
    findings = []
    for row in read_lock(root)[0]:
        copy = row['copy']
        checkout = checkouts.get(row['repository'])
        if checkout is None:
            findings.append((copy, f"no --verify checkout for repository "
                                   f"{row['repository']}"))
            continue
        shown = git(checkout, 'show', f"{row['commit']}:{row['source']}")
        if shown.returncode:
            findings.append((copy, f"{row['source']} at {row['commit']} is "
                                   'not in the checkout: ' +
                                   shown.stderr.decode(errors='replace')
                                   .strip()))
            continue
        path = Path(root) / copy
        if not path.is_file() or path.read_bytes() != shown.stdout:
            findings.append((copy, f"differs from {row['source']} at "
                                   f"{row['commit']}"))
        tagged = git(checkout, 'rev-parse', '--verify', '--quiet',
                     f"refs/tags/{row['tag']}^{{commit}}")
        if tagged.stdout.decode().strip() != row['commit']:
            findings.append((copy, f"tag {row['tag']} is not at "
                                   f"{row['commit']} in the checkout"))
    return findings


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--root', type=Path, default=SOURCE,
                        help='source tree to check (default: this one)')
    parser.add_argument('--verify', metavar='REPOSITORY=CHECKOUT',
                        action='append', default=[],
                        help='also compare each copy with its source at '
                        'the pinned commit in the checkout of the '
                        "repository its row names, for example --verify "
                        'chips=PATH --verify crime=PATH')
    args = parser.parse_args(argv)
    checkouts = {}
    for item in args.verify:
        name, _, path = item.partition('=')
        if not name or not path:
            parser.error(f'--verify wants REPOSITORY=CHECKOUT, not {item}')
        checkouts[name] = Path(path)
    findings = check(args.root)
    if checkouts:
        findings += verify(args.root, checkouts)
    for path, message in findings:
        print(f'{path}: {message}')
    return 1 if findings else 0


if __name__ == '__main__':
    sys.exit(main())
