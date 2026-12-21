# SPDX-License-Identifier: BSD-3-Clause

"""Report where the manual's :re: citations have drifted from the RE repos.

A citation pins an RE page at a commit. Given local clones of the RE
repositories, this lists the pins whose cited file has changed since, the
anchors that no longer exist at the clone's tip, and the pages with no :re:
at all, each with the RE directories that share a device name. It needs the
clones, so CI does not run it.

    python3 scripts/sgi_model/re_drift.py CLONES_DIR [--check]
        [--branch REPO=BRANCH ...]

CLONES_DIR holds one clone per repository, named as the repository. The tip
is the clone's checked-out branch, or BRANCH where re_citation.BRANCHES or
--branch names one. --check exits 1 when an anchor or its file is missing at
the tip, or a pin is not in the tip's history.
"""

from __future__ import annotations

import argparse
import importlib.machinery
import importlib.util
import pathlib
import re
import subprocess
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from sgi_model import re_citation  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[2]
# RE directories that name a part: devices/NAME and platforms/NAME[/NAME].
PART_ROOTS = ('devices', 'platforms')

_HEADING = re.compile(r'^ {0,3}#{1,6}[ \t]+(.*?)(?:[ \t]+#+)?[ \t]*$')
_UNDERLINE = re.compile(r'^ {0,3}(=+|-+)[ \t]*$')
# A line that cannot be the title of a setext heading.
_NOT_TITLE = re.compile(r'^(?: {4}|\t|\s*(?:[-*+]|\d+[.)])(?:\s|$)|\s*>|'
                        r'\s*(?:=+|-+|(?:[-*_] *){3,})\s*$)')
_FENCE = re.compile(r'^ {0,3}(```|~~~)')
_HTML_ANCHOR = re.compile(r'<a\s[^>]*?(?:id|name)="([^"]+)"')
_DEVICE_NAMES = re.compile(r'-device (?:``)?([a-z0-9][a-z0-9_.-]*)'
                           r'|models it as ``([a-z0-9][a-z0-9_.-]*)``')


def slug(heading):
    """Forge anchor for a heading: lowercase, punctuation dropped, spaces
    to hyphens."""
    text = re.sub(r'<[^>]*>', '', heading)
    text = re.sub(r'!?\[([^\]]*)\]\([^)]*\)', r'\1', text)
    # Emphasis marks go, but underscores inside code spans and words stay.
    text = ''.join(
        part if i % 2 else re.sub(r'(?<!\w)(_{1,2})(.+?)\1(?!\w)', r'\2',
                                  part.replace('*', ''))
        for i, part in enumerate(re.split(r'`+', text))).strip().lower()
    return re.sub(r'\s', '-', re.sub(r'[^\w\s-]', '', text))


def anchors(markdown):
    """Return the set of heading and explicit HTML anchors in a page."""
    found, seen, fenced, prev = set(), {}, False, ''
    for line in markdown.splitlines():
        if _FENCE.match(line):
            fenced = not fenced
        if fenced:
            continue
        found.update(_HTML_ANCHOR.findall(line))
        m = _HEADING.match(line)
        title = m.group(1) if m else (
            prev if _UNDERLINE.match(line) and prev else None)
        prev = '' if m or _NOT_TITLE.match(line) else line.strip()
        if title is None:
            continue
        base = slug(title)
        n = seen.get(base, 0)
        seen[base] = n + 1
        found.add(base if n == 0 else f'{base}-{n}')
    return found


class Clone:
    """One RE repository clone, read through git at its tip: the named
    branch, else the checked-out one."""

    def __init__(self, path, branch=None):
        self.path = pathlib.Path(path)
        self._blobs = {}
        tip = None
        refs = ((f'refs/heads/{branch}', f'refs/remotes/origin/{branch}')
                if branch else ('HEAD',))
        for ref in refs:
            tip = self.resolve(ref)
            if tip:
                break
        if tip is None:
            raise RuntimeError(f'{self.path}: no commit at '
                               f'{branch or "HEAD"}; check out the branch or '
                               'pass --branch REPO=BRANCH')
        self.tip = tip

    def git(self, *args, check=True):
        run = subprocess.run(['git', '-C', str(self.path), *args],
                             capture_output=True, text=True, check=False)
        if check and run.returncode:
            raise RuntimeError(f'git {" ".join(args)}: {run.stderr.strip()}')
        return run.stdout if run.returncode == 0 else None

    def resolve(self, commit):
        out = self.git('rev-parse', '--verify', '-q', f'{commit}^{{commit}}',
                       check=False)
        return out.strip() if out else None

    def is_ancestor(self, commit):
        run = subprocess.run(['git', '-C', str(self.path), 'merge-base',
                              '--is-ancestor', commit, self.tip],
                             capture_output=True, check=False)
        return run.returncode == 0

    def show(self, rev, path):
        key = (rev, path)
        if key not in self._blobs:
            self._blobs[key] = self.git('show', f'{rev}:{path}', check=False)
        return self._blobs[key]

    def changed_lines(self, commit, path):
        out = self.git('diff', '--numstat', commit, self.tip, '--', path)
        total = 0
        for line in out.splitlines():
            added, deleted = line.split('\t')[:2]
            total += int(added) + int(deleted) if added != '-' else 1
        return total

    def part_dirs(self):
        """Map a normalised part name to the RE directories carrying it."""
        out = self.git('ls-tree', '-r', '-d', '--name-only', self.tip,
                       *PART_ROOTS) or ''
        parts = {}
        for name in out.splitlines():
            top, *rest = name.split('/')
            if 1 <= len(rest) <= 2 and top in PART_ROOTS:
                parts.setdefault(normal(rest[-1]), []).append(name)
        return parts


def normal(name):
    return re.sub(r'[-_.]', '', name.lower())


def device_names(page, text):
    """Names the page gives its device: its file name and the QEMU device
    names it documents, without a vendor prefix."""
    names = {page.stem}
    for m in _DEVICE_NAMES.finditer(text):
        names.add(m.group(1) or m.group(2))
    out = set()
    for name in names:
        out.add(normal(name))
        out.add(normal(re.sub(r'^(sgi|psitech)-', '', name)))
    return {n for n in out if len(n) > 2}


def pages(root):
    """The pages the docs lint covers, by its own list."""
    path = ROOT / 'scripts/ci/sgi-docs-lint.py'
    loader = importlib.machinery.SourceFileLoader('sgi_docs_lint', str(path))
    lint = importlib.util.module_from_spec(
        importlib.util.spec_from_loader('sgi_docs_lint', loader))
    loader.exec_module(lint)
    found = sorted((root / lint.PAGES).rglob('*.rst'))
    return found + [root / p for p in lint.EXTRA_PAGES
                    if (root / p).exists()]


def scan(root, clones_dir, branches=None):
    """Return (stale, missing, skipped, bare, clones) for the pages under
    root."""
    stale, missing, skipped, bare = [], [], [], []
    branches = {**re_citation.BRANCHES, **(branches or {})}
    clones = {repo: Clone(pathlib.Path(clones_dir) / repo, branches.get(repo))
              if (pathlib.Path(clones_dir) / repo).is_dir() else None
              for repo in re_citation.REPOSITORIES}
    for page in pages(root):
        text = page.read_text(encoding='utf-8')
        rel = str(page.relative_to(root))
        cites = list(re_citation.find(text))
        if not cites:
            bare.append((rel, page, text))
        for offset, body in cites:
            try:
                cite = re_citation.parse(body)
            except ValueError:
                continue
            where = f'{rel}:{text.count(chr(10), 0, offset) + 1}'
            repo = cite.repo
            clone = clones[repo]
            if clone is None:
                skipped.append((where, f'no clone of {repo}'))
                continue
            check_one(clone, cite, where, stale, missing, skipped)
    return stale, missing, skipped, bare, clones


def check_one(clone, cite, where, stale, missing, skipped):
    pin = clone.resolve(cite.commit)
    if pin is None:
        skipped.append((where, f'{cite.repo} pin {cite.commit[:12]} is not '
                        'in the clone'))
        return
    if not clone.is_ancestor(pin):
        missing.append((where, cite, 'pin is not in the history of the tip'))
    tip_text = clone.show(clone.tip, cite.path)
    if tip_text is None:
        missing.append((where, cite, 'file missing at tip'))
    elif cite.anchor not in anchors(tip_text):
        old = clone.show(pin, cite.path)
        was = old is not None and cite.anchor in anchors(old)
        missing.append((where, cite, 'anchor removed since the pin' if was
                        else 'anchor not in the pinned file either'))
    if pin != clone.tip and tip_text is not None:
        n = clone.changed_lines(pin, cite.path)
        if n:
            stale.append((where, cite, pin, clone.tip, n))


def candidates(bare, clones):
    """Yield (page, [RE directories]) for each page without a :re:."""
    index = {repo: c.part_dirs() for repo, c in clones.items() if c}
    for rel, page, text in bare:
        names = device_names(page, text)
        hits = [f'{repo} {d}' for repo, parts in sorted(index.items())
                for n in sorted(names) for d in parts.get(n, [])]
        yield rel, sorted(set(hits))


def report(root, clones_dir, out=sys.stdout, branches=None):
    stale, missing, skipped, bare, clones = scan(root, clones_dir, branches)
    for where, cite, pin, tip, n in stale:
        print(f'stale {where} {cite.repo} {cite.path} pin {pin[:12]} '
              f'tip {tip[:12]} {n} changed lines', file=out)
    for where, cite, why in missing:
        print(f'missing {where} {cite.repo} {cite.path}#{cite.anchor} '
              f'@{cite.commit[:12]}: {why}', file=out)
    for where, why in skipped:
        print(f'skipped {where} {why}', file=out)
    found = 0
    for rel, hits in candidates(bare, clones):
        found += bool(hits)
        print(f'no-re {rel}: ' + ('; '.join(hits) if hits
                                  else 'no candidate'), file=out)
    indexed = ', '.join(r for r, c in sorted(clones.items()) if c)
    print(f'indexed for candidates: {indexed or "nothing"}; a page with no '
          'candidate may still have an RE page in a repository not listed',
          file=out)
    print(f'summary: {len(stale)} stale pins, {len(missing)} missing '
          f'anchors, files or pins, {len(skipped)} citations skipped, '
          f'{len(bare)} pages without :re: ({found} with candidates)',
          file=out)
    return len(missing)


def repo_branch(text):
    repo, _, branch = text.partition('=')
    if repo not in re_citation.REPOSITORIES or not branch:
        raise argparse.ArgumentTypeError(
            f'"{text}" is not REPO=BRANCH with REPO one of '
            + ', '.join(re_citation.REPOSITORIES))
    return repo, branch


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('clones', type=pathlib.Path,
                        help='directory holding one clone per RE repository')
    parser.add_argument('--root', type=pathlib.Path, default=ROOT,
                        help='QEMU tree whose pages to scan')
    parser.add_argument('--branch', action='append', default=[],
                        type=repo_branch, metavar='REPO=BRANCH',
                        help='read REPO at BRANCH, not its checked-out one')
    parser.add_argument('--check', action='store_true',
                        help='exit 1 on an anchor, file or pin missing at '
                        'the tip')
    args = parser.parse_args()
    try:
        bad = report(args.root, args.clones, branches=dict(args.branch))
    except RuntimeError as err:
        parser.exit(2, f'{parser.prog}: error: {err}\n')
    return 1 if args.check and bad else 0


if __name__ == '__main__':
    raise SystemExit(main())
