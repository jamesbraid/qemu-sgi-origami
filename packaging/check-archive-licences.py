#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Fail if a release archive's licenses/ differs from licence-manifest.json.

Usage: check-archive-licences.py ARCHIVE...
"""

import functools
import importlib.util
import json
import re
import sys
import tarfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PLATFORM = re.compile(r'-(linux|macos|windows|android)-([a-z0-9_]+?)(-tests)?'
                      r'\.(tar\.gz|zip)$')
# {v} in a manifest name stands for a version such as 4.8.0 or v4.8.0.
VERSION = r'v?\d+(?:\.\d+)+'
PLACEHOLDER = re.compile(r'<YEAR>|<COPYRIGHT HOLDER>')
# The Rust toolchain's own catalogue of licence templates; it ships no notices.
TEMPLATE_OK = re.compile(r'rust\..*')
# vcpkg ports the Android build installs with no files: libiconv is libc's from
# API 28, dirent is for Windows.
EMPTY_ON_ANDROID = {'dirent', 'libiconv'}


@functools.cache
def load_packager():
    spec = importlib.util.spec_from_file_location('sgi_package',
                                                  HERE / 'sgi-package.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@functools.cache
def manifest():
    return json.loads((HERE / 'licence-manifest.json').read_text('utf-8'))


def pattern(name):
    parts = (re.escape(p) for p in name.split('{v}'))
    return re.compile(f'(?:{VERSION})'.join(parts))


def read_archive(path):
    """Map each file's name in the archive to its bytes."""
    if path.name.endswith('.zip'):
        with zipfile.ZipFile(path) as archive:
            return {i.filename: archive.read(i) for i in archive.infolist()
                    if not i.is_dir()}
    with tarfile.open(path) as archive:
        return {m.name.removeprefix('./'): archive.extractfile(m).read()
                for m in archive if m.isfile()}


def derived(files, names, packager, label):
    """Messages for texts that what the archive ships calls for."""
    wanted = []
    if 'lib/libc++_shared.so' in files:
        wanted.append('libc++.')
    runtime = packager.GCC_RUNTIME_PACKAGES + packager.LLVM_RUNTIME_PACKAGES
    for name in sorted(files):
        dll = re.fullmatch(r'bin/([^/]+\.dll)', name)
        if not dll:
            continue
        dll = dll.group(1)
        if dll in ('dxcompiler.dll', 'dxil.dll'):
            wanted.append('dxc.')
        elif any(p.match(dll) for p, _ in runtime):
            wanted += [f'{package}.' for p, package in runtime if p.match(dll)]
        else:
            yield f'{label}: bin/{dll} is no known runtime library'
    receipt = files.get('android-build-receipt.json')
    if receipt:
        data = json.loads(receipt)
        for dep in data['dependencies']:
            port = dep['Package']
            if (dep.get('Architecture') == data['triplet']
                    and not port.startswith('vcpkg-')
                    and port not in EMPTY_ON_ANDROID):
                wanted.append(f'{port}.copyright')
    for prefix in sorted(set(wanted)):
        if not any(n.startswith(prefix) for n in names):
            yield f'{label}: nothing in licenses/ starts with {prefix}'


def problems(path):
    """The messages for one archive; empty when it is complete."""
    match = PLATFORM.search(path.name)
    if not match:
        return [f'{path.name}: not a release archive name']
    kind, arch = match.group(1), match.group(2)
    key = f'windows-{arch}' if kind == 'windows' else kind
    patterns = manifest().get(key)
    if patterns is None:
        return [f'{path.name}: licence-manifest.json has no {key} list']
    files = read_archive(path)
    texts = {n[len('licenses/'):]: data for n, data in files.items()
             if n.startswith('licenses/') and '/' not in n[len('licenses/'):]}
    found = []
    compiled = [(p, pattern(p)) for p in patterns]
    for name in sorted(texts):
        hits = [p for p, rx in compiled if rx.fullmatch(name)]
        if len(hits) != 1:
            found.append(f'{path.name}: licenses/{name} matches '
                         f'{len(hits)} manifest names, not one')
        if not texts[name].strip():
            found.append(f'{path.name}: licenses/{name} is empty')
        elif (PLACEHOLDER.search(texts[name].decode('utf-8', 'replace'))
              and not TEMPLATE_OK.fullmatch(name)):
            found.append(f'{path.name}: licenses/{name} still has '
                         'template fields in place of a notice')
    for text, rx in compiled:
        if not any(rx.fullmatch(name) for name in texts):
            found.append(f'{path.name}: no licenses/{text}')
    found += derived(files, texts, load_packager(), path.name)
    return found


def main(argv):
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    found = [line for arg in argv for line in problems(Path(arg))]
    for line in found:
        print(line, file=sys.stderr)
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
