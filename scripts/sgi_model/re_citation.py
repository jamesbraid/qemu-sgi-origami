# SPDX-License-Identifier: BSD-3-Clause
"""Parse the :re: citation of an RE repository page, shared by the role, the
lint and the extractor; the form is in docs/devel/sgi-manual-pages.rst."""

import re
from dataclasses import dataclass

REPOSITORIES = ('chips', 'cobalt', 'crime', 'gr2', 'gr4', 'kona', 'kudzu',
                'newport', 'odsy', 'psitech', 'stonewire', 'sysco',
                'voyager')
# Where a repository's maintained work lives when it is not the clone's
# checked-out branch: gr2 and gr4 main is upstream's, ours is origami-re.
BRANCHES = {'gr2': 'origami-re', 'gr4': 'origami-re'}
RATINGS = ('established', 'observed', 'software expectation', 'inferred',
           'approximation', 'unknown')
# What the RE page's cited source is: a specification page, a measurement
# on a real machine, or software (a driver, firmware or shipped binary).
KINDS = ('spec page', 'measurement', 'software')
MIRROR = 'https://github.com/jamesbraid/'

ROLE = re.compile(r':re:`([^`]*)`')
CODE = re.compile(r'``.*?``', re.S)
_HEAD = re.compile(r'(?P<repo>[a-z0-9]+) (?P<path>[\w./-]+)#(?P<anchor>[\w.-]+)'
                   r' @(?P<commit>[0-9a-f]{12,40})')


@dataclass(frozen=True)
class Citation:
    repo: str
    path: str
    anchor: str
    commit: str
    rating: str
    kind: str

    def url(self):
        return (f'{MIRROR}{self.repo}/blob/{self.commit}/{self.path}'
                f'#{self.anchor}')

    def shown(self):
        return (f'[{self.repo} {self.path.rsplit("/", 1)[-1]}#{self.anchor}'
                f' @{self.commit[:12]}, {self.rating}, {self.kind}]')


def parse(text):
    """Return the Citation for the body of a :re: role, or raise ValueError."""
    parts = [' '.join(p.split()) for p in text.split(';')]
    if len(parts) != 3:
        raise ValueError('a :re: citation reads "REPO PATH#ANCHOR @COMMIT; '
                         'RATING; KIND"')
    head = _HEAD.fullmatch(parts[0])
    if not head:
        raise ValueError(f'"{parts[0]}" is not "REPO PATH#ANCHOR @COMMIT" '
                         'with a 12 to 40 digit lowercase hex commit')
    if head['repo'] not in REPOSITORIES:
        raise ValueError(f'"{head["repo"]}" is not an RE repository')
    if '..' in head['path'].split('/') or head['path'].startswith('/'):
        raise ValueError(f'path "{head["path"]}" must stay inside the '
                         'repository')
    if parts[1] not in RATINGS:
        raise ValueError(f'rating "{parts[1]}" is not one of the six in '
                         'sgi-ratings')
    if parts[2] not in KINDS:
        raise ValueError(f'source kind "{parts[2]}" is not one of '
                         + ', '.join(KINDS))
    # Software alone never makes a fact established or observed.
    if parts[2] == 'software' and parts[1] in ('established', 'observed') \
            or parts[1] == 'software expectation' and parts[2] != 'software':
        raise ValueError(f'rating "{parts[1]}" does not fit a "{parts[2]}" '
                         'source: software is a software expectation at best')
    return Citation(head['repo'], head['path'], head['anchor'],
                    head['commit'], parts[1], parts[2])


def find(text):
    """Yield (offset, body) for each :re: role outside double-backtick
    literals."""
    masked = CODE.sub(lambda m: ' ' * len(m.group(0)), text)
    for m in ROLE.finditer(masked):
        yield m.start(), text[m.start(1):m.end(1)]
