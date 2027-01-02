#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check packaging/sgi-package.py's naming, flags, library check and archives."""

import importlib.machinery
import importlib.util
import io
import json
import re
import shutil
import struct
import subprocess
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
_LOADER = importlib.machinery.SourceFileLoader(
    'sgi_package', str(HERE / 'sgi-package.py'))
_SPEC = importlib.util.spec_from_loader('sgi_package', _LOADER)
pkg = importlib.util.module_from_spec(_SPEC)
_LOADER.exec_module(pkg)


# MAME's docs/legal/BSD-3-Clause as the crate ships it: the filled copy's text
# below its notice, under the unfilled first line.
MAME_TEMPLATE = ('Copyright <YEAR> <COPYRIGHT HOLDER>\n\n' + (
    HERE / 'licenses/mame.BSD-3-Clause').read_text().split('\n\n', 1)[1])


class Naming(unittest.TestCase):
    def test_tag_gives_label(self):
        self.assertEqual(pkg.parse_tag('sgi-origami-11.1.50-1', '11.1.50'),
                         '11.1.50-1')

    def test_bad_tags_are_refused(self):
        for tag in ('sgi-11.1.50-1', 'sgi-origami-11.1.50', 'v11.1.0',
                    'sgi-origami-11.1.50-1-rc'):
            with self.assertRaises(pkg.PackageError, msg=tag):
                pkg.parse_tag(tag, '11.1.50')

    def test_tag_must_match_the_tree(self):
        with self.assertRaises(pkg.PackageError):
            pkg.parse_tag('sgi-origami-11.2.50-1', '11.1.50')

    def test_archive_names(self):
        names = {
            ('linux', 'x86_64'): 'linux-x86_64.tar.gz',
            ('linux', 'arm64'): 'linux-arm64.tar.gz',
            ('macos', 'arm64'): 'macos-arm64.tar.gz',
            ('macos', 'x86_64'): 'macos-x86_64.tar.gz',
            ('windows', 'x86_64'): 'windows-x86_64.zip',
            ('windows', 'arm64'): 'windows-arm64.zip',
        }
        self.assertEqual(set(names), set(pkg.PLATFORMS))
        for (name, arch), suffix in names.items():
            self.assertEqual(pkg.archive_name('11.1.50-1', name, arch),
                             f'sgi-origami-11.1.50-1-{suffix}')

    def test_development_label(self):
        self.assertEqual(pkg.development_label('11.1.50', 'abcdef0123'),
                         '11.1.50-gabcdef0')


class PackageVersion(unittest.TestCase):
    def test_release_is_named_by_its_tag(self):
        self.assertEqual(pkg.package_version('sgi-origami-11.1.50-1',
                                             '11.1.50', 'unused'),
                         'sgi-origami 11.1.50-1')

    def test_untagged_build_is_the_last_release_plus_distance_and_commit(self):
        with tempfile.TemporaryDirectory() as directory:
            def git(*args):
                return subprocess.check_output(
                    ['git', '-C', directory, '-c', 'user.name=t',
                     '-c', 'user.email=t@example.com', *args], text=True)
            git('init', '-q')
            git('commit', '-q', '--allow-empty', '-m', 'one')
            git('tag', '-a', '-m', 'release', 'sgi-origami-11.1.50-1')
            git('tag', '-a', '-m', 'other', 'v9.0.0')
            for n in ('two', 'three'):
                git('commit', '-q', '--allow-empty', '-m', n)
            commit = git('rev-parse', 'HEAD').strip()
            with mock.patch.object(pkg, 'SOURCE', Path(directory)):
                version = pkg.package_version(None, '11.1.50', commit)
                self.assertEqual(
                    version, f'sgi-origami 11.1.50-1-2-g{commit[:10]}')
                git('tag', '-d', 'sgi-origami-11.1.50-1')
                with self.assertRaises(pkg.PackageError):
                    pkg.package_version(None, '11.1.50', commit)


class MissingTags(unittest.TestCase):
    def test_package_stops_before_installing_libraries(self):
        args = mock.Mock(platform=None, tag=None, commit='0' * 40)
        with (mock.patch.object(pkg, 'host_platform', return_value='linux'),
              mock.patch.object(pkg, 'host_architecture', return_value='x86_64'),
              mock.patch.object(pkg, 'package_version',
                                side_effect=pkg.PackageError('no tags')),
              mock.patch.object(pkg, 'ensure_vcpkg') as vcpkg,
              mock.patch.object(pkg, 'install_libraries') as libraries):
            with self.assertRaises(pkg.PackageError):
                pkg.package(args)
        vcpkg.assert_not_called()
        libraries.assert_not_called()


    def test_windows_checks_the_rust_version_before_the_libraries(self):
        args = mock.Mock(platform=None, tag=None, commit='0' * 40,
                         work_dir=Path(tempfile.mkdtemp()))
        self.addCleanup(shutil.rmtree, args.work_dir)
        with (mock.patch.object(pkg, 'host_platform', return_value='windows'),
              mock.patch.object(pkg, 'host_architecture',
                                return_value='x86_64'),
              mock.patch.object(pkg, 'source_version', return_value='11.1.50'),
              mock.patch.object(pkg, 'git_commit', return_value='0' * 40),
              mock.patch.object(pkg, 'development_label', return_value='dev'),
              mock.patch.object(pkg, 'package_version', return_value='1'),
              mock.patch.object(pkg, 'output',
                                return_value='rustc 1.100.2 (abc 2026-12-01)'),
              mock.patch.object(pkg, 'ensure_vcpkg') as vcpkg):
            with self.assertRaises(pkg.PackageError):
                pkg.package(args)
        vcpkg.assert_not_called()


class MacCross(unittest.TestCase):
    def test_only_an_intel_mac_builds_for_another_architecture(self):
        def stop(host_arch, platform):
            args = mock.Mock(platform=platform, tag=None, commit='0' * 40)
            with (mock.patch.object(pkg, 'host_platform',
                                    return_value='macos'),
                  mock.patch.object(pkg, 'host_architecture',
                                    return_value=host_arch),
                  mock.patch.object(pkg, 'package_version',
                                    side_effect=pkg.PackageError('passed')),
                  self.assertRaises(pkg.PackageError) as raised):
                pkg.package(args)
            return str(raised.exception)

        self.assertEqual(stop('x86_64', 'macos-arm64'), 'passed')
        self.assertIn('natively', stop('arm64', 'macos-x86_64'))


class Flags(unittest.TestCase):
    def test_every_platform_gets_the_common_list(self):
        for name, _arch in pkg.PLATFORMS:
            flags = pkg.configure_flags(name)
            self.assertIn(
                '--target-list=mips64-softmmu,mips64el-softmmu,ia64-softmmu,i386-softmmu',
                flags)
            self.assertIn('--enable-chd', flags)
        self.assertIn('--enable-alsa', pkg.configure_flags('linux'))
        self.assertIn('--enable-vmnet', pkg.configure_flags('macos'))
        self.assertIn('--enable-dsound', pkg.configure_flags('windows'))
        self.assertNotIn('--enable-dsound', pkg.configure_flags('linux'))

    def test_every_emulator_is_built_and_packed(self):
        self.assertIn('qemu-system-mips64', pkg.PROGRAMS)
        self.assertIn('qemu-system-mips64el', pkg.PROGRAMS)
        self.assertIn('qemu-system-ia64', pkg.PROGRAMS)
        self.assertIn('qemu-system-i386', pkg.PROGRAMS)

    def test_architecture_flags_apply_to_that_architecture_only(self):
        self.assertIn('--disable-werror',
                      pkg.configure_flags('windows', 'arm64'))
        self.assertNotIn('--disable-werror',
                         pkg.configure_flags('windows', 'x86_64'))
        self.assertNotIn('--disable-werror', pkg.configure_flags('windows'))

    def test_only_vcpkg_is_searched_for_libraries_off_linux(self):
        # MSYS2's login shell sets PKG_CONFIG_PATH, which pkg-config searches before the libdir.
        inherited = {'PKG_CONFIG_PATH': '/mingw64/lib/pkgconfig'}
        with mock.patch.dict(pkg.os.environ, inherited):
            for name in ('windows', 'macos'):
                env = pkg.build_environment(name, Path('/v'), Path('/w'))
                self.assertFalse('PKG_CONFIG_PATH' in env, name)
                self.assertEqual(env['PKG_CONFIG_LIBDIR'], '/v/lib/pkgconfig')

    def test_rust_follows_rust_platforms(self):
        for name in {n for n, _ in pkg.PLATFORMS}:
            self.assertEqual('--enable-rust' in pkg.configure_flags(name),
                             name in pkg.RUST_PLATFORMS, name)


class Runtime(unittest.TestCase):
    def test_clang_environment_has_llvm_runtime(self):
        with mock.patch.dict('os.environ', {'MSYSTEM': 'CLANGARM64'}):
            names = [p for _, p in pkg.runtime_packages()]
        self.assertIn('libc++', names)
        self.assertNotIn('libstdc++', names)
        with mock.patch.dict('os.environ', {'MSYSTEM': 'MINGW64'}):
            names = [p for _, p in pkg.runtime_packages()]
        self.assertIn('libstdc++', names)


class SubprojectLicences(unittest.TestCase):
    def test_rust_crate_licences_are_found_through_the_wrap(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp)
            crate = source / 'subprojects/anyhow-1.0.98'
            crate.mkdir(parents=True)
            (crate / 'LICENSE-MIT').write_text('mit')
            (crate / 'Cargo.toml').write_text('')
            (source / 'subprojects/anyhow-1-rs.wrap').write_text(
                '[wrap-file]\ndirectory = anyhow-1.0.98\n')
            build = source / 'build'
            (build / 'meson-info').mkdir(parents=True)
            (build / 'meson-info/intro-projectinfo.json').write_text(
                '{"subprojects": [{"name": "anyhow-1-rs"}]}')
            old, pkg.SOURCE = pkg.SOURCE, source
            try:
                found = pkg.used_subproject_licences(build)
            finally:
                pkg.SOURCE = old
        self.assertEqual([(p.name, n) for p, n in found],
                         [('LICENSE-MIT', 'anyhow-1.0.98.LICENSE-MIT')])

    def test_libchdman_ships_the_licences_of_the_code_it_vendors(self):
        crate = 'libchdman-rs-0.289.5'
        expected = {f'{crate}.{name}': f'{crate}/{path}' for name, path in (
            ('LICENSE', 'LICENSE'),
            ('mame.COPYING', 'mame-chd-src/COPYING'),
            ('mame.BSD-3-Clause', 'mame-chd-src/docs/legal/BSD-3-Clause'),
            ('md5.h', 'mame-chd-src/src/lib/util/md5.h'),
            ('lzma-sdk.txt', 'mame-chd-src/3rdparty/lzma/DOC/lzma-sdk.txt'),
            ('flac.COPYING.Xiph', 'mame-chd-src/3rdparty/flac/COPYING.Xiph'),
            ('utf8proc.LICENSE.md', 'mame-chd-src/3rdparty/utf8proc/LICENSE.md'),
            ('zstd.COPYING', 'mame-chd-src/3rdparty/zstd/COPYING'),
            ('zstd.LICENSE', 'mame-chd-src/3rdparty/zstd/LICENSE'))}
        with tempfile.TemporaryDirectory() as tmp:
            source, crate_dir = self.libchdman_source(Path(tmp))
            build = self.build_with(source, 'libchdman')
            with mock.patch.object(pkg, 'SOURCE', source):
                found = pkg.used_subproject_licences(build)
                expected[f'{crate}.mame.BSD-3-Clause'] = (
                    pkg.HERE / 'licenses/mame.BSD-3-Clause').read_text()
                self.assertEqual({n: p.read_text() for p, n in found}, expected)
                self.assertEqual(len(found), len(expected))
                (crate_dir / 'mame-chd-src/3rdparty/zstd/LICENSE').unlink()
                with self.assertRaisesRegex(pkg.PackageError, 'zstd/LICENSE'):
                    pkg.used_subproject_licences(build)

    def test_mame_template_ships_filled_in_and_a_changed_one_stops_the_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, crate_dir = self.libchdman_source(Path(tmp))
            build = self.build_with(source, 'libchdman')
            template = crate_dir / 'mame-chd-src/docs/legal/BSD-3-Clause'
            with mock.patch.object(pkg, 'SOURCE', source):
                shipped = {n: p.read_text() for p, n in
                           pkg.used_subproject_licences(build)}
                text = shipped['libchdman-rs-0.289.5.mame.BSD-3-Clause']
                self.assertNotRegex(text, '<YEAR>|<COPYRIGHT HOLDER>')
                for holder in ('Aaron Giles', 'Nathan Woods', 'R. Belmont',
                               'Vas Crabb'):
                    self.assertIn(holder, text)
                template.write_text(MAME_TEMPLATE + 'A new clause.\n')
                with self.assertRaisesRegex(pkg.PackageError, 'no longer matches'):
                    pkg.used_subproject_licences(build)
                with mock.patch.object(pkg, 'FILLED_LICENCES', {}):
                    with self.assertRaisesRegex(pkg.PackageError, 'no filled copy'):
                        pkg.used_subproject_licences(build)

    def libchdman_source(self, source):
        crate = source / 'subprojects/libchdman-rs-0.289.5'
        for rel in ('LICENSE', 'mame-chd-src/COPYING',
                    'mame-chd-src/docs/legal/BSD-3-Clause',
                    'mame-chd-src/src/lib/util/md5.h',
                    'mame-chd-src/3rdparty/lzma/DOC/lzma-sdk.txt',
                    'mame-chd-src/3rdparty/flac/COPYING.Xiph',
                    'mame-chd-src/3rdparty/utf8proc/LICENSE.md',
                    'mame-chd-src/3rdparty/zstd/COPYING',
                    'mame-chd-src/3rdparty/zstd/LICENSE'):
            (crate / rel).parent.mkdir(parents=True, exist_ok=True)
            (crate / rel).write_text(f'libchdman-rs-0.289.5/{rel}')
        (crate / 'mame-chd-src/docs/legal/BSD-3-Clause').write_text(
            MAME_TEMPLATE)
        (source / 'subprojects/libchdman.wrap').write_text(
            '[wrap-file]\ndirectory = libchdman-rs-0.289.5\n')
        return source, crate

    def build_with(self, source, name):
        build = source / 'build'
        (build / 'meson-info').mkdir(parents=True)
        (build / 'meson-info/intro-projectinfo.json').write_text(
            json.dumps({'subprojects': [{'name': name}]}))
        return build


class Libraries(unittest.TestCase):
    ELF = """\
Dynamic section at offset 0x1 contains 3 entries:
  Tag        Type                         Name/Value
 0x0000000000000001 (NEEDED)             Shared library: [libasound.so.2]
 0x0000000000000001 (NEEDED)             Shared library: [libz.so.1]
"""
    PE = """\
\tDLL Name: KERNEL32.dll
\tDLL Name: libwinpthread-1.dll
"""
    MACHO = """\
bin/qemu-img:
\t/usr/lib/libSystem.B.dylib (compatibility version 1.0.0, current version 1.0.0)
\t/opt/homebrew/lib/libglib-2.0.0.dylib (compatibility version 1.0.0)
"""

    def test_parsers(self):
        self.assertEqual(pkg.elf_needed(self.ELF),
                         ['libasound.so.2', 'libz.so.1'])
        self.assertEqual(pkg.pe_needed(self.PE),
                         ['KERNEL32.dll', 'libwinpthread-1.dll'])
        self.assertEqual(pkg.macho_needed(self.MACHO),
                         ['/usr/lib/libSystem.B.dylib',
                          '/opt/homebrew/lib/libglib-2.0.0.dylib'])

    def test_host_libraries(self):
        self.assertTrue(pkg.is_host_library('linux', 'libasound.so.2'))
        self.assertFalse(pkg.is_host_library('linux', 'libz.so.1'))
        self.assertTrue(pkg.is_host_library('linux', 'ld-linux-aarch64.so.1'))
        self.assertTrue(pkg.is_host_library('macos',
                                            '/usr/lib/libSystem.B.dylib'))
        self.assertFalse(pkg.is_host_library('macos',
                                             '/opt/homebrew/lib/libz.dylib'))
        self.assertTrue(pkg.is_host_library('windows', 'KERNEL32.dll'))
        self.assertTrue(pkg.is_host_library('windows', 'ncrypt.dll'))
        self.assertTrue(pkg.CRYPTO_DLLS.match('libgnutls-30.dll'))
        self.assertFalse(pkg.CRYPTO_DLLS.match('libwinpthread-1.dll'))
        self.assertFalse(pkg.is_host_library('windows',
                                             'libwinpthread-1.dll'))

    def test_windows_opengl_stays_a_host_library(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bin_dir, system = root / 'bin', root / 'system32'
            bin_dir.mkdir()
            system.mkdir()
            (bin_dir / 'qemu-system-mips64.exe').touch()
            (system / 'OPENGL32.dll').write_bytes(b'Windows system DLL')
            with (mock.patch.dict('os.environ', {'PATH': str(system)}),
                  mock.patch.object(pkg, 'output',
                                    return_value='\tDLL Name: OPENGL32.dll\n')):
                origins = pkg.copy_windows_dlls(bin_dir, [])
            self.assertEqual(origins, {})
            self.assertFalse((bin_dir / 'OPENGL32.dll').exists())

    def check(self, name, wanted, present=()):
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir = Path(tmp)
            (bin_dir / 'qemu-img').touch()
            for lib in present:
                (bin_dir / lib).touch()
            return pkg.stray_libraries(
                name, bin_dir,
                lambda _name, path: wanted.get(path.name, []))

    def test_missing_library_is_reported(self):
        self.assertEqual(
            self.check('linux', {'qemu-img': ['libc.so.6', 'libz.so.1']}),
            ['qemu-img: libz.so.1'])

    def test_library_in_the_archive_is_followed(self):
        wanted = {'qemu-img': ['libz.so.1'], 'libz.so.1': ['libfoo.so.1']}
        self.assertEqual(self.check('linux', wanted, ['libz.so.1']),
                         ['libz.so.1: libfoo.so.1'])


class Licences(unittest.TestCase):
    def prefix(self, tmp, ports):
        prefix = Path(tmp) / 'prefix'
        for port, text in ports.items():
            (prefix / 'share' / port).mkdir(parents=True)
            (prefix / 'share' / port / 'copyright').write_text(text)
        return prefix

    def test_vcpkg_copyright_is_copied_unless_overridden(self):
        ports = {'gmp': 'vcpkg gmp', 'nettle': 'vcpkg nettle',
                 'libunistring': 'vcpkg libunistring', 'vcpkg-cmake': 'x'}
        with tempfile.TemporaryDirectory() as tmp:
            licences = Path(tmp) / 'licences'
            licences.mkdir()
            pkg.copy_library_licences(self.prefix(tmp, ports), licences)
            self.assertEqual((licences / 'gmp.copyright').read_text(),
                             'vcpkg gmp')
            self.assertEqual((licences / 'nettle.copyright').read_bytes(),
                             (pkg.HERE / 'licenses/nettle.copyright')
                             .read_bytes())
            self.assertFalse((licences / 'vcpkg-cmake.copyright').exists())

    def test_a_cross_build_ships_the_host_tools_licences_too(self):
        with tempfile.TemporaryDirectory() as tmp:
            licences = Path(tmp) / 'licences'
            licences.mkdir()
            target = self.prefix(Path(tmp) / 't', {
                'nettle': 'n', 'libunistring': 'u', 'gmp': 'target'})
            host = self.prefix(Path(tmp) / 'h',
                               {'gettext': 'g', 'gmp': 'host'})
            pkg.copy_library_licences(target, licences, host)
            self.assertEqual((licences / 'gettext.copyright').read_text(), 'g')
            self.assertEqual((licences / 'gmp.copyright').read_text(), 'target')

    def test_gpu_notices_ship_only_with_the_gpu_back_end(self):
        for config, shipped in (('#define CONFIG_HAVE_SGI_GPU\n', True),
                                ('#define CONFIG_HAVE_RUST\n', False)):
            with tempfile.TemporaryDirectory() as tmp:
                build, licences = Path(tmp) / 'build', Path(tmp) / 'licences'
                build.mkdir()
                licences.mkdir()
                (build / 'config-host.h').write_text(config)
                pkg.copy_gpu_notices(build, licences)
                self.assertEqual(
                    (licences / 'sgi-gpu.THIRD-PARTY-NOTICES.txt').exists(),
                    shipped)

    def test_override_needs_its_library(self):
        with tempfile.TemporaryDirectory() as tmp:
            licences = Path(tmp) / 'licences'
            licences.mkdir()
            with self.assertRaises(pkg.PackageError):
                pkg.copy_library_licences(self.prefix(tmp, {'gmp': 'x'}),
                                          licences)

    def test_runtime_licences_are_always_shipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            mingw = Path(tmp) / 'mingw64'
            runtime = {'libstdc++': ['COPYING3', 'COPYING.RUNTIME'],
                       'libgcc': ['COPYING3', 'COPYING.RUNTIME'],
                       'winpthreads': ['COPYING']}
            for package, texts in runtime.items():
                (mingw / 'share/licenses' / package).mkdir(parents=True)
                for text in texts:
                    (mingw / 'share/licenses' / package / text).write_text(
                        package + text)
            licences = Path(tmp) / 'licences'
            licences.mkdir()
            pkg.copy_runtime_licences(mingw, ['libgcc_s_seh-1.dll'], licences)
            self.assertEqual(sorted(p.name for p in licences.iterdir()),
                             ['libgcc.COPYING.RUNTIME', 'libgcc.COPYING3',
                              'libstdc++.COPYING.RUNTIME',
                              'libstdc++.COPYING3', 'winpthreads.COPYING'])

    def test_unknown_runtime_dll_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(pkg.PackageError):
                pkg.copy_runtime_licences(Path(tmp), ['libfoo-1.dll'],
                                          Path(tmp))

    def test_runtime_without_texts_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(pkg.PackageError):
                pkg.copy_runtime_licences(Path(tmp), [], Path(tmp))


class Roms(unittest.TestCase):
    def test_visual_workstation_roms_are_packed(self):
        for name, roms in (('linux', ['kvmvapic.bin', 'pxe-eepro100.rom']),
                           ('macos', ['pxe-eepro100.rom']),
                           ('windows', ['pxe-eepro100.rom'])):
            with tempfile.TemporaryDirectory() as tmp:
                pkg.copy_roms(name, Path(tmp))
                found = sorted(p.name for p in (Path(tmp) / 'share/qemu').iterdir())
                self.assertEqual(found, roms)


class Archives(unittest.TestCase):
    def stage(self, tmp):
        stage = Path(tmp) / 'stage'
        (stage / 'bin').mkdir(parents=True)
        (stage / 'share/keymaps').mkdir(parents=True)
        (stage / 'bin/qemu-img').write_bytes(b'x')
        (stage / 'bin/qemu-img').chmod(0o755)
        (stage / 'share/keymaps/de').write_text('map')
        return stage

    def test_tar_has_no_wrapping_directory_and_keeps_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / 'out.tar.gz'
            pkg.write_archive('linux', self.stage(tmp), target, 1000)
            with tarfile.open(target) as archive:
                members = {m.name: m for m in archive.getmembers()}
            self.assertIn('bin/qemu-img', members)
            self.assertEqual(members['bin/qemu-img'].mode, 0o755)
            self.assertEqual(members['share/keymaps/de'].mode, 0o644)
            self.assertEqual(members['bin/qemu-img'].uid, 0)

    def test_archive_is_reproducible(self):
        with tempfile.TemporaryDirectory() as tmp:
            stage = self.stage(tmp)
            first, second = Path(tmp) / 'a.tar.gz', Path(tmp) / 'b.tar.gz'
            pkg.write_archive('linux', stage, first, 1000)
            pkg.write_archive('linux', stage, second, 1000)
            self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_zip_layout(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / 'out.zip'
            pkg.write_archive('windows', self.stage(tmp), target, 0)
            with zipfile.ZipFile(target) as archive:
                self.assertEqual(sorted(archive.namelist()),
                                 ['bin/qemu-img', 'share/keymaps/de'])


class RustLicences(unittest.TestCase):
    def test_texts_are_copied_and_a_missing_directory_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix, licences = Path(tmp) / 'mingw64', Path(tmp) / 'licenses'
            licences.mkdir()
            with self.assertRaises(pkg.PackageError):
                pkg.copy_rust_licences(prefix, licences)
            doc = prefix / 'share/doc/rustc'
            (doc / 'licenses').mkdir(parents=True)
            (doc / 'licenses/MIT.txt').write_text('mit')
            (doc / 'COPYRIGHT-library.html').write_text('holders')
            pkg.copy_rust_licences(prefix, licences)
            self.assertEqual(sorted(p.name for p in licences.iterdir()),
                             ['rust.COPYRIGHT-library.html', 'rust.MIT.txt'])

    def test_a_toolchain_without_the_holder_notices_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix, licences = Path(tmp) / 'sysroot', Path(tmp) / 'licenses'
            licences.mkdir()
            texts = prefix / 'share/doc/rust/licenses'
            texts.mkdir(parents=True)
            (texts / 'MIT.txt').write_text('mit')
            with self.assertRaises(pkg.PackageError):
                pkg.copy_rust_licences(prefix, licences, 'rust')

    def test_given_notices_replace_the_toolchains_own(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix, licences = Path(tmp) / 'mingw64', Path(tmp) / 'licenses'
            licences.mkdir()
            texts = prefix / 'share/doc/rustc/licenses'
            texts.mkdir(parents=True)
            (texts / 'MIT.txt').write_text('mit')
            (prefix / 'share/doc/rustc/COPYRIGHT-library.html').write_text('stub')
            full = Path(tmp) / 'full.html'
            full.write_text('with crates')
            pkg.copy_rust_licences(prefix, licences, notices=full)
            self.assertEqual(
                (licences / 'rust.COPYRIGHT-library.html').read_text(),
                'with crates')

    def test_the_official_notices_are_fetched_pinned_and_version_checked(self):
        member = 'rustc-1.100.1-x/rustc/share/doc/rust/COPYRIGHT-library.html'
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / 'pin').mkdir()
            (tmp / 'work').mkdir()
            component = tmp / 'rustc.tar.xz'
            with tarfile.open(component, 'w:xz') as tar:
                data = b'full notices'
                info = tarfile.TarInfo(member)
                info.size = len(data)
                tar.addfile(info, io.BytesIO(data))
                directory = tarfile.TarInfo(
                    'rustc-1.100.1-x/rustc/share/doc/rust')
                directory.type = tarfile.DIRTYPE
                tar.addfile(directory)
            pin = {'version': '1.100.1', 'url': component.as_uri(),
                   'sha256': pkg.sha256(component), 'member': member}
            old, pkg.HERE = pkg.HERE, tmp / 'pin'
            try:
                (tmp / 'pin/rust-notices.json').write_text(json.dumps(pin))
                for text in ('rustc 1.100.1 (20ddd0171 2026-11-25)\n',
                             'rustc 1.100.1 (20ddd0171 2026-11-25) '
                             '(Rev1, Built by MSYS2 project)\n'):
                    found = pkg.fetch_rust_notices(tmp / 'work', text)
                    self.assertEqual(found.read_bytes(), b'full notices')
                for text in ('rustc 1.100.2 (abc 2026-12-01) '
                             '(Rev1, Built by MSYS2 project)\n', ''):
                    with self.assertRaises(pkg.PackageError):
                        pkg.fetch_rust_notices(tmp / 'work', text)
                pin['sha256'] = '0' * 64
                (tmp / 'pin/rust-notices.json').write_text(json.dumps(pin))
                found.unlink()
                with self.assertRaises(pkg.PackageError):
                    pkg.fetch_rust_notices(tmp / 'work',
                                           'rustc 1.100.1 (abc 2026-11-25)\n')
                for bad in ('rustc-1.100.1-x/missing.html',
                            'rustc-1.100.1-x/rustc/share/doc/rust'):
                    pin.update(sha256=pkg.sha256(component), member=bad)
                    (tmp / 'pin/rust-notices.json').write_text(
                        json.dumps(pin))
                    with self.assertRaises(pkg.PackageError):
                        pkg.fetch_rust_notices(
                            tmp / 'work', 'rustc 1.100.1 (abc 2026-11-25)\n')
            finally:
                pkg.HERE = old

    def test_the_pin_is_a_hashed_official_release_component(self):
        pin = json.loads((HERE / 'rust-notices.json').read_text(
            encoding='utf-8'))
        self.assertRegex(pin['url'], r'^https://static\.rust-lang\.org/dist/'
                         rf'.*/rustc-{re.escape(pin["version"])}-')
        self.assertRegex(pin['sha256'], r'^[0-9a-f]{64}$')
        self.assertTrue(pin['member'].endswith(
            '/rustc/share/doc/rust/COPYRIGHT-library.html'))


class Dxc(unittest.TestCase):
    NAMES = ['bin\\x64\\dxcompiler.dll', 'bin\\x64\\dxil.dll',
             'bin\\arm64\\dxil.dll', 'inc\\hlsl\\LICENCE.txt',
             'LICENSE-LLVM.txt', 'LICENCE-MIT.txt']

    def zip(self, tmp, names=None):
        path = Path(tmp) / 'dxc.zip'
        with zipfile.ZipFile(path, 'w') as z:
            for name in self.NAMES if names is None else names:
                z.writestr(name, name)
        return path

    def test_dlls_and_licences_are_copied(self):
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir, licences = Path(tmp) / 'bin', Path(tmp) / 'licenses'
            bin_dir.mkdir()
            licences.mkdir()
            pkg.copy_dxc(self.zip(tmp), bin_dir, licences)
            self.assertEqual(sorted(p.name for p in bin_dir.iterdir()),
                             ['dxcompiler.dll', 'dxil.dll'])
            self.assertEqual((bin_dir / 'dxil.dll').read_text(),
                             'bin\\x64\\dxil.dll')
            self.assertEqual(sorted(p.name for p in licences.iterdir()),
                             ['dxc.LICENCE-MIT.txt', 'dxc.LICENSE-LLVM.txt'])

    def test_a_zip_without_the_dlls_or_licences_is_refused(self):
        for names in (self.NAMES[2:], self.NAMES[:4]):
            with tempfile.TemporaryDirectory() as tmp:
                for d in ('bin', 'licenses'):
                    (Path(tmp) / d).mkdir()
                with self.assertRaises(pkg.PackageError):
                    pkg.copy_dxc(self.zip(tmp, names), Path(tmp) / 'bin',
                                 Path(tmp) / 'licenses')

    def test_the_download_is_checked_against_the_pinned_hash(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            data = self.zip(tmp)
            pin = {'url': (tmp / 'dxc.zip').as_uri(),
                   'sha256': pkg.sha256(data)}
            (tmp / 'pin').mkdir()
            (tmp / 'work').mkdir()
            old, pkg.HERE = pkg.HERE, tmp / 'pin'
            try:
                (tmp / 'pin/dxc.json').write_text(json.dumps(pin))
                # The file URL names the zip in tmp, the work directory is
                # elsewhere, so this downloads.
                self.assertEqual(pkg.fetch_dxc(tmp / 'work').name, 'dxc.zip')
                pin['sha256'] = '0' * 64
                (tmp / 'pin/dxc.json').write_text(json.dumps(pin))
                (tmp / 'work/dxc.zip').unlink()
                with self.assertRaises(pkg.PackageError):
                    pkg.fetch_dxc(tmp / 'work')
            finally:
                pkg.HERE = old

    def test_the_pin_is_a_hashed_release_url(self):
        pin = json.loads((HERE / 'dxc.json').read_text(encoding='utf-8'))
        self.assertTrue(pin['url'].startswith(
            'https://github.com/microsoft/DirectXShaderCompiler/releases/'))
        self.assertRegex(pin['sha256'], r'^[0-9a-f]{64}$')


def windows_program(kind, data):
    """A PE file holding one resource of the given type, id 1."""
    def table(entry, target):
        return struct.pack('<12xHHII', 0, 1, entry, target)

    resources = (table(kind, 0x80000018) + table(1, 0x80000030)
                 + table(0x409, 0x48)
                 + struct.pack('<IIII', 0x1000 + 0x58, len(data), 0, 0) + data)
    optional = bytearray(240)
    struct.pack_into('<H', optional, 0, 0x20b)
    struct.pack_into('<I', optional, 128, 0x1000)
    header = b'MZ'.ljust(0x3c, b'\0') + struct.pack('<I', 0x40)
    header += struct.pack('<4sHH12xHH', b'PE\0\0', 0, 1, 240, 0)
    section = struct.pack('<8x4I16x', len(resources), 0x1000,
                          len(resources), 0x200)
    return (header + optional + section).ljust(0x200, b'\0') + resources


class CodePage(unittest.TestCase):
    def test_a_program_without_the_utf8_manifest_is_named(self):
        manifest = (pkg.SOURCE / 'pc-bios/qemu.manifest').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            for name, kind in (('with.exe', 24), ('text-only.exe', 10)):
                (Path(tmp) / name).write_bytes(windows_program(kind, manifest))
            self.assertEqual(pkg.programs_without_utf8(Path(tmp)),
                             ['text-only.exe'])


class GpuBackEnd(unittest.TestCase):
    def test_gpu_linked_reads_config_host(self):
        for config, linked in (('#define CONFIG_HAVE_SGI_GPU\n', True),
                               ('#undef CONFIG_HAVE_SGI_GPU\n', False)):
            with tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / 'config-host.h').write_text(config)
                self.assertEqual(pkg.gpu_linked(Path(tmp)), linked)


if __name__ == '__main__':
    unittest.main()
