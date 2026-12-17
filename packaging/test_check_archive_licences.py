#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
import importlib.machinery
import importlib.util
import io
import json
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load(name, file):
    loader = importlib.machinery.SourceFileLoader(name, str(HERE / file))
    module = importlib.util.module_from_spec(
        importlib.util.spec_from_loader(name, loader))
    loader.exec_module(module)
    return module


check = load('check_archive_licences', 'check-archive-licences.py')
pkg = load('sgi_package', 'sgi-package.py')

# Archive names of each platform kind in the manifest, one test class each.
KINDS = {
    'linux': 'sgi-origami-1-linux-x86_64.tar.gz',
    'macos': 'sgi-origami-1-macos-arm64.tar.gz',
    'windows-x86_64': 'sgi-origami-1-windows-x86_64.zip',
    'windows-arm64': 'sgi-origami-1-windows-arm64.zip',
    'android': 'sgi-origami-1-android-arm64.tar.gz',
}
RECEIPT = {'triplet': 'arm64-android', 'dependencies': [
    {'Package': 'glib', 'Architecture': 'arm64-android'},
    {'Package': 'zlib', 'Architecture': 'arm64-android'},
    {'Package': 'libiconv', 'Architecture': 'arm64-android'},
    {'Package': 'vcpkg-cmake', 'Architecture': 'x64-linux'},
    {'Package': 'gettext', 'Architecture': 'x64-linux'}]}


def concrete(name):
    return name.replace('{v}', '4.8.0')


def write(path, files):
    if path.name.endswith('.zip'):
        with zipfile.ZipFile(path, 'w') as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        return
    with tarfile.open(path, 'w:gz') as archive:
        for name, data in files.items():
            info = tarfile.TarInfo(name)
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))


def files_for(kind):
    """What a complete archive of this kind holds."""
    files = {'licenses/' + concrete(n): b'text'
             for n in check.manifest()[kind]}
    if kind.startswith('windows'):
        files['bin/dxcompiler.dll'] = files['bin/dxil.dll'] = b'dll'
    if kind == 'android':
        files['lib/libc++_shared.so'] = b'elf'
        files['android-build-receipt.json'] = json.dumps(RECEIPT).encode()
    return files


class Base(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)

    def problems(self, kind, files, name=None):
        path = self.dir / (name or KINDS[kind])
        write(path, files)
        return check.problems(path)


class EveryKind(Base):
    def test_a_complete_archive_of_each_kind_passes(self):
        for kind in KINDS:
            with self.subTest(kind):
                self.assertEqual(self.problems(kind, files_for(kind)), [])

    def test_removing_any_one_text_fails_for_each_kind(self):
        for kind in KINDS:
            for name in check.manifest()[kind]:
                with self.subTest(kind=kind, name=name):
                    files = files_for(kind)
                    del files['licenses/' + concrete(name)]
                    found = self.problems(kind, files)
                    self.assertIn(f'{KINDS[kind]}: no licenses/{name}', found)

    def test_the_android_tests_archive_needs_the_same_texts(self):
        files = files_for('android')
        del files['licenses/qemu.COPYING']
        del files['android-build-receipt.json']
        found = self.problems('android', files, 'sgi-origami-1-android-arm64-tests.tar.gz')
        self.assertEqual(found, ['sgi-origami-1-android-arm64-tests.tar.gz: '
                                 'no licenses/qemu.COPYING'])

    def test_a_text_the_manifest_does_not_name_fails(self):
        files = files_for('macos')
        files['licenses/newlib.copyright'] = b'text'
        self.assertEqual(self.problems('macos', files), [
            f'{KINDS["macos"]}: licenses/newlib.copyright matches 0 manifest '
            'names, not one'])

    def test_an_empty_text_fails(self):
        files = files_for('macos')
        files['licenses/qemu.COPYING.LIB'] = b' \n'
        self.assertEqual(self.problems('macos', files),
                         [f'{KINDS["macos"]}: licenses/qemu.COPYING.LIB is empty'])

    def test_template_fields_fail_except_in_the_rust_ncsa_template(self):
        files = files_for('linux')
        files['licenses/libchdman-rs-1.2.3.mame.BSD-3-Clause'] = (
            b'Copyright <YEAR> <COPYRIGHT HOLDER>\n')
        files['licenses/rust.MIT.txt'] = b'Copyright <YEAR> <COPYRIGHT HOLDER>\n'
        files['licenses/rust.NCSA.txt'] = b'Copyright (c) <YEAR> <OWNER>\n'
        found = self.problems('linux', files)
        self.assertEqual(found, [
            f'{KINDS["linux"]}: licenses/libchdman-rs-1.2.3.mame.BSD-3-Clause '
            'still has template fields in place of a notice',
            f'{KINDS["linux"]}: licenses/rust.MIT.txt still has template '
            'fields in place of a notice'])

    def test_every_kind_ships_the_rust_standard_library_notices(self):
        for kind in KINDS:
            with self.subTest(kind):
                self.assertIn('rust.COPYRIGHT-library.html',
                              check.manifest()[kind])

    def test_a_name_that_is_not_a_release_archive_is_refused(self):
        self.assertEqual(self.problems('linux', files_for('linux'), 'notes.tar.gz'),
                         ['notes.tar.gz: not a release archive name'])


class LinuxExtras(Base):
    def test_the_static_libstdcxx_and_the_dsp_crate_texts_are_required(self):
        for text in ('libstdc++.copyright', 'libstdc++.GPL-3',
                     'dsp56300-{v}.LICENSE'):
            with self.subTest(text):
                files = files_for('linux')
                del files['licenses/' + concrete(text)]
                self.assertEqual(self.problems('linux', files), [
                    f'{KINDS["linux"]}: no licenses/{text}'])

    def test_macos_does_not_carry_them(self):
        for text in ('libstdc++.copyright', 'dsp56300-{v}.LICENSE'):
            self.assertNotIn(text, check.manifest()['macos'])


class ShippedThingsNeedTheirTexts(Base):
    def test_dxc_dlls_need_the_dxc_texts(self):
        files = {n: d for n, d in files_for('windows-x86_64').items()
                 if not n.startswith('licenses/dxc.')}
        found = self.problems('windows-x86_64', files)
        self.assertIn(f'{KINDS["windows-x86_64"]}: nothing in licenses/ '
                      'starts with dxc.', found)

    def test_a_runtime_dll_needs_its_package_text_and_an_unknown_one_fails(self):
        name = 'sgi-origami-1-windows-x86_64.zip'
        files = files_for('windows-x86_64')
        files['bin/libstdc++-6.dll'] = b'dll'
        del files['licenses/libstdc++.COPYING3']
        del files['licenses/libstdc++.COPYING.RUNTIME']
        self.assertIn(f'{name}: nothing in licenses/ starts with libstdc++.',
                      [m for m in self.problems('windows-x86_64', files)])
        files = files_for('windows-x86_64')
        files['bin/libfoo-1.dll'] = b'dll'
        self.assertEqual(self.problems('windows-x86_64', files),
                         [f'{name}: bin/libfoo-1.dll is no known runtime library'])

    def test_libcxx_shared_needs_the_libcxx_notice(self):
        files = files_for('android')
        del files['licenses/libc++.NOTICE']
        found = self.problems('android', files)
        self.assertIn(f'{KINDS["android"]}: nothing in licenses/ starts with libc++.',
                      found)

    def test_every_port_the_android_receipt_installs_needs_its_text(self):
        receipt = json.loads(json.dumps(RECEIPT))
        receipt['dependencies'].append(
            {'Package': 'libnew', 'Architecture': 'arm64-android'})
        files = files_for('android')
        files['android-build-receipt.json'] = json.dumps(receipt).encode()
        self.assertEqual(self.problems('android', files), [
            f'{KINDS["android"]}: nothing in licenses/ starts with '
            'libnew.copyright'])


class ManifestFollowsPackaging(unittest.TestCase):
    def test_every_text_the_packager_copies_is_in_every_manifest_list(self):
        manifest = check.manifest()
        fixed = [target for _, target in pkg.LICENSE_FILES]
        fixed.append('sgi-gpu.THIRD-PARTY-NOTICES.txt')
        for kind, names in manifest.items():
            for target in fixed:
                self.assertIn(target, names, kind)
            for suffixes in pkg.SUBPROJECT_LICENCES.values():
                for _, suffix in suffixes:
                    self.assertTrue(
                        any(n.endswith('.' + suffix) for n in names),
                        f'{kind}: {suffix}')
        for _, target in pkg.LINUX_RUNTIME_LICENCES:
            self.assertIn(target, manifest['linux'])

    def test_the_manifest_names_one_file_each(self):
        for kind, names in check.manifest().items():
            self.assertEqual(len(names), len(set(names)), kind)


if __name__ == '__main__':
    unittest.main()
