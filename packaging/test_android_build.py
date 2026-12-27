#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
import importlib.machinery
import importlib.util
import hashlib
import json
import os
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
LOADER = importlib.machinery.SourceFileLoader('android_build', str(HERE / 'android-build.py'))
SPEC = importlib.util.spec_from_loader('android_build', LOADER)
android = importlib.util.module_from_spec(SPEC)
LOADER.exec_module(android)


def fake_llvm(args, **kwargs):
    """What llvm-readelf and llvm-nm print for a good Android arm64 program."""
    return {
        ('llvm-readelf', '-hW'): 'Class: ELF64\nType: DYN (Shared object file)\nMachine: AArch64\n',
        ('llvm-readelf', '-lW'): ('[Requesting program interpreter: /system/bin/linker64]\n'
                                  '  LOAD 0x000000 0x000000 0x000000 0x100 0x100 R 0x4000\n'),
        ('llvm-readelf', '-dW'): ' 0x1 (NEEDED) Shared library: [libc.so]\n',
        ('llvm-nm', '--defined-only'): '0000000000001000 T coroutine_asm_switch\n',
    }[Path(args[0]).name, args[1]]


RUSTLIB = '/opt/rustup/toolchains/1.100.0-x86_64-unknown-linux-gnu/lib/rustlib/aarch64-linux-android/lib'


def with_runpath(program, runpath, tag='RUNPATH'):
    """What llvm-readelf -dW says for `program` when it has a search path."""
    def capture(args, **kwargs):
        text = fake_llvm(args)
        if args[1] == '-dW' and Path(args[-1]).name == program:
            text += f' 0x1d ({tag}) Library {tag.lower()}: [{runpath}]\n'
        return text
    return capture


def make_build(root):
    """A build directory laid out as android-build.py leaves it."""
    build, work, out = root / 'build', root / 'work', root / 'out'
    (build / 'meson-info').mkdir(parents=True)
    (build / 'meson-info/intro-projectinfo.json').write_text('{"subprojects": []}')
    notice = work / 'installed/arm64-android/share/glib/copyright'
    notice.parent.mkdir(parents=True)
    notice.write_text('glib')
    for program in android.PROGRAMS:
        (build / program).parent.mkdir(parents=True, exist_ok=True)
        (build / program).write_bytes(b'\x7fELF')
    receipt = {'programs': {name: {'needed': ['libc.so']} for name in android.PROGRAMS}}
    (build / 'android-build-receipt.json').write_text(json.dumps(receipt))
    (build / 'config-host.h').write_text('#define CONFIG_HAVE_SGI_GPU 1\n')
    (build / 'tests/unit').mkdir(parents=True)
    for test in android.PUBLISHED_TESTS:
        (build / 'tests/unit' / test).write_bytes(b'\x7fELF' + test.encode())
    return build, work, out


LIBCXX_NOTICE = ('The LLVM Project is under the Apache License v2.0\n'
                 'The libc++ library is dual licensed under both the University of Illinois\n')


def make_ndk(root, notice=LIBCXX_NOTICE):
    """An NDK with libc++_shared.so for arm64 and, if given, its licence notice."""
    llvm = root / 'ndk/toolchains/llvm/prebuilt/linux-x86_64'
    (llvm / 'sysroot/usr/lib/aarch64-linux-android').mkdir(parents=True)
    (llvm / 'sysroot/usr/lib/aarch64-linux-android/libc++_shared.so').write_bytes(b'\x7fELFlib')
    if notice is not None:
        (llvm / 'NOTICE').write_text(notice)
    return root / 'ndk'


def needing_libcxx(build):
    """Record in the build's receipt that a program imports libc++_shared.so."""
    receipt = json.loads((build / 'android-build-receipt.json').read_text())
    receipt['programs']['qemu-img']['needed'].append('libc++_shared.so')
    (build / 'android-build-receipt.json').write_text(json.dumps(receipt))


def with_libcxx(args, **kwargs):
    text = fake_llvm(args)
    return text + ' 0x1 (NEEDED) Shared library: [libc++_shared.so]\n' if args[1] == '-dW' else text


class AndroidBuild(unittest.TestCase):
    def setUp(self):
        sysroot = tempfile.TemporaryDirectory()
        self.addCleanup(sysroot.cleanup)
        self.sysroot = Path(sysroot.name)
        texts = self.sysroot / 'share/doc/rust/licenses'
        texts.mkdir(parents=True)
        (texts / 'Apache-2.0.txt').write_text('apache')
        (texts.parent / 'COPYRIGHT-library.html').write_text('holders')
        patcher = patch.object(android, 'rust_sysroot', return_value=self.sysroot)
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_configure_keeps_android_runtime_dynamic(self):
        args = android.configure_args(Path('/ndk'), 'arm64')
        self.assertIn('--target-list=mips64-softmmu,mips64el-softmmu,ia64-softmmu,i386-softmmu', args)
        self.assertIn('--with-devices-mips64=android', args)
        self.assertIn('--with-devices-mips64el=android', args)
        self.assertIn('--with-devices-i386=android', args)
        self.assertFalse([arg for arg in args if arg.startswith('--with-devices-ia64')])
        self.assertIn('--enable-chd', args)
        self.assertIn('--enable-werror', args)
        self.assertIn('--with-coroutine=asm', args)
        self.assertIn('--enable-rust', args)
        self.assertIn('--disable-dsp56300-jit', args)
        self.assertFalse([arg for arg in args if 'android_ahb' in arg])
        self.assertIn('--audio-drv-list=aaudio', args)
        self.assertIn('--extra-ldflags=-Wl,-z,max-page-size=16384', args)
        self.assertNotIn('--static', args)
        self.assertNotIn('-Dprefer_static=true', args)

    def test_configure_and_ninja_override_ambient_python_hash_seed(self):
        revision = 'a' * 40
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            status = work / 'installed/vcpkg/status'
            status.parent.mkdir(parents=True)
            status.touch()
            with (
                patch.dict(os.environ, {'PYTHONHASHSEED': 'random', 'PATH': '/tools'}),
                patch.object(android, 'check_ndk'),
                patch.object(android, 'ensure_vcpkg', return_value=work / 'vcpkg'),
                patch.object(android, 'prepare_wheels'),
                patch.object(android, 'PROGRAMS', ()),
                patch.object(android, 'drop_host_search_paths') as drop,
                patch.object(android, 'capture', side_effect=['', revision, '{}', 'clang', 'ninja']),
                patch.object(android, 'run') as run,
            ):
                android.build(Path('/ndk'), work, 'arm64', 2, False, revision,
                              'sgi-origami 11.1.50-1-2-gabcdef0123')

            drop.assert_called_once()
            self.assertEqual(drop.call_args.args[0], work / 'qemu-arm64/pyvenv/bin/python')
            configure, ninja = run.call_args_list[1:]
            self.assertEqual(configure.args[0][0], str(android.SOURCE / 'configure'))
            self.assertEqual(ninja.args[0][0], 'ninja')
            self.assertIn('--with-pkgversion=sgi-origami 11.1.50-1-2-gabcdef0123',
                          configure.args[0])
            for step in (configure, ninja):
                self.assertEqual(step.kwargs['env']['PYTHONHASHSEED'], '0')
                self.assertEqual(step.kwargs['env']['PATH'], '/tools')
            receipt = json.loads((work / 'qemu-arm64/android-build-receipt.json').read_text())
            self.assertEqual(receipt['python_hash_seed'], '0')

    def test_build_fails_when_a_linked_program_still_has_a_host_search_path(self):
        revision = 'a' * 40
        elf = fake_llvm([Path('llvm-readelf'), '-hW'])
        dynamic = ' 0x1d (RUNPATH) Library runpath: [' + RUSTLIB + ']\n'
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            status = work / 'installed/vcpkg/status'
            status.parent.mkdir(parents=True)
            status.touch()
            with (
                patch.object(android, 'check_ndk'),
                patch.object(android, 'ensure_vcpkg', return_value=work / 'vcpkg'),
                patch.object(android, 'prepare_wheels'),
                patch.object(android, 'PROGRAMS', ('qemu-img',)),
                patch.object(android, 'drop_host_search_paths'),
                patch.object(android, 'capture',
                             side_effect=['', revision, '{}', 'clang', 'ninja', elf, dynamic, '']),
                patch.object(android, 'run'),
                self.assertRaisesRegex(ValueError, 'build-host library search path'),
            ):
                android.build(Path('/ndk'), work, 'arm64', 2, False, revision, 'sgi-origami x')

    def test_x86_uses_its_android_compiler(self):
        args = android.configure_args(Path('/ndk'), 'x86_64')
        self.assertIn('--cc=/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android30-clang', args)
        self.assertEqual(android.TRIPLETS['x86_64'], 'x64-android')

    def test_elf_rejects_unbundled_or_unknown_libraries(self):
        android.check_needed({'libc.so', 'libm.so', 'libdl.so', 'libaaudio.so',
                              'libc++_shared.so'})
        with self.assertRaises(ValueError):
            android.check_needed({'libglib-2.0.so.0'})
        with self.assertRaises(ValueError):
            android.check_needed({'libprivate.so'})

    def test_archive_holds_stripped_programs_and_licences(self):
        with tempfile.TemporaryDirectory() as directory:
            build, work, out = make_build(Path(directory))
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=fake_llvm)):
                archive = android.pack(build, Path('/ndk'), work, 'arm64', out,
                                       None)
            self.assertRegex(archive.name, r'^sgi-origami-.*-android-arm64\.tar\.gz$')
            with tarfile.open(archive) as tar:
                names = tar.getnames()
            for name in ('bin/qemu-system-mips64', 'bin/qemu-system-mips64el',
                         'bin/qemu-system-ia64', 'bin/qemu-system-i386', 'bin/qemu-img',
                         'bin/qemu-sgi-machine-init', 'share/qemu/pxe-eepro100.rom',
                         'licenses/ipxe.txt', 'licenses/glib.copyright',
                         'licenses/qemu.COPYING', 'android-build-receipt.json'):
                self.assertIn(name, names)
            self.assertNotIn('lib/libc++_shared.so', names)

    def test_tests_archive_holds_the_unstripped_emulator_tests_and_checksums(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build, work, out = make_build(root)
            ndk = make_ndk(root)
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=with_libcxx)):
                archive = android.pack(build, ndk, work, 'arm64', out, None)
            tests = archive.with_name(archive.name.replace('.tar.gz', '-tests.tar.gz'))
            with tarfile.open(tests) as tar:
                names = tar.getnames()
                files = [m.name for m in tar.getmembers() if m.isfile() and m.name != 'SHA256SUMS']
                sums = tar.extractfile('SHA256SUMS').read().decode()
                emulator = tar.extractfile('qemu-system-mips64-unstripped').read()
            self.assertEqual(emulator, (build / 'qemu-system-mips64').read_bytes())
            for name in ('SHA256SUMS', 'README.md', 'lib/libc++_shared.so',
                         'licenses/glib.copyright', 'licenses/qemu.COPYING',
                         'licenses/libc++.NOTICE',
                         'qemu-system-mips64-unstripped', *android.PUBLISHED_TESTS):
                self.assertIn(name, names)
            self.assertEqual(sorted(line.split('  ')[1] for line in sums.splitlines()), sorted(files))
            self.assertIn(hashlib.sha256(emulator).hexdigest() + '  qemu-system-mips64-unstripped', sums)

    def test_archive_ships_the_libcxx_licence_with_libcxx_and_refuses_without_it(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build, work, out = make_build(root)
            needing_libcxx(build)
            ndk = make_ndk(root)
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=with_libcxx)):
                archive = android.pack(build, ndk, work, 'arm64', out, None)
            with tarfile.open(archive) as tar:
                self.assertEqual(tar.extractfile('licenses/libc++.NOTICE').read().decode(),
                                 LIBCXX_NOTICE)
                self.assertIn('lib/libc++_shared.so', tar.getnames())
        for notice in (None, 'The LLVM Project is under the Apache License v2.0\n'):
            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                build, work, out = make_build(root)
                needing_libcxx(build)
                ndk = make_ndk(root, notice)
                with (self.subTest(notice=notice),
                      patch.object(android, 'run'),
                      patch.object(android, 'capture', side_effect=with_libcxx),
                      self.assertRaisesRegex(ValueError, 'libc[+][+]')):
                    android.pack(build, ndk, work, 'arm64', out, None)

    def test_archives_ship_the_gpu_and_rust_std_licences(self):
        with tempfile.TemporaryDirectory() as directory:
            build, work, out = make_build(Path(directory))
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=fake_llvm)):
                archive = android.pack(build, Path('/ndk'), work, 'arm64', out, None)
            for name in (archive.name, archive.name.replace('.tar.gz', '-tests.tar.gz')):
                with tarfile.open(archive.with_name(name)) as tar:
                    names = tar.getnames()
                    self.assertEqual(tar.extractfile('licenses/rust.Apache-2.0.txt').read(), b'apache')
                    self.assertEqual(tar.extractfile('licenses/rust.COPYRIGHT-library.html').read(), b'holders')
                self.assertIn('licenses/sgi-gpu.THIRD-PARTY-NOTICES.txt', names)

    def test_gpu_notices_only_ship_when_the_gpu_back_end_linked(self):
        with tempfile.TemporaryDirectory() as directory:
            build, work, out = make_build(Path(directory))
            (build / 'config-host.h').write_text('')
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=fake_llvm)):
                archive = android.pack(build, Path('/ndk'), work, 'arm64', out, None)
            with tarfile.open(archive) as tar:
                self.assertNotIn('licenses/sgi-gpu.THIRD-PARTY-NOTICES.txt', tar.getnames())

    def test_archive_refuses_a_toolchain_without_rust_licence_texts(self):
        with tempfile.TemporaryDirectory() as directory:
            build, work, out = make_build(Path(directory))
            (self.sysroot / 'share/doc/rust/licenses/Apache-2.0.txt').unlink()
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=fake_llvm),
                  self.assertRaisesRegex(ValueError, 'Rust licence')):
                android.pack(build, Path('/ndk'), work, 'arm64', out, None)

    def test_archive_refuses_a_toolchain_without_the_rust_holder_notices(self):
        with tempfile.TemporaryDirectory() as directory:
            build, work, out = make_build(Path(directory))
            (self.sysroot / 'share/doc/rust/COPYRIGHT-library.html').unlink()
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=fake_llvm),
                  self.assertRaisesRegex(ValueError, 'Rust standard library notices')):
                android.pack(build, Path('/ndk'), work, 'arm64', out, None)

    def test_tests_archive_refuses_a_test_without_16k_alignment(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build, work, out = make_build(root)
            def short(args, **kwargs):
                return fake_llvm(args).replace('0x4000', '0x1000')
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=short),
                  self.assertRaises(ValueError)):
                android.pack_tests(android.load_packager(), build, Path('/ndk'), work,
                                   'arm64', out, 'x')

    def test_search_paths_may_only_stay_inside_the_program_directory(self):
        def dynamic(path, tag='RUNPATH'):
            return f' 0x1d ({tag}) Library {tag.lower()}: [{path}]\n'
        for fine in ('', dynamic('$ORIGIN'), dynamic('$ORIGIN/'), dynamic('$ORIGIN/../lib')):
            android.check_search_paths(fine, 'qemu-img')
        for host in (dynamic('$ORIGIN/:' + RUSTLIB), dynamic(RUSTLIB), dynamic('lib'),
                     dynamic('/data/lib', 'RPATH')):
            with self.assertRaises(ValueError, msg=host):
                android.check_search_paths(host, 'qemu-img')
        self.assertEqual(android.host_search_paths(
            ' 0x1d (RUNPATH) Library runpath: [$ORIGIN/:' + RUSTLIB + ']\n'), [RUSTLIB])

    def test_build_edits_host_paths_out_of_only_the_programs_that_have_them(self):
        runpath = ' 0x1d (RUNPATH) Library runpath: [$ORIGIN/:' + RUSTLIB + ']\n'
        listings = {'qemu-system-mips64': runpath, 'qemu-img': ' 0x1d (RUNPATH) Library runpath: [$ORIGIN/]\n'}
        with (patch.object(android, 'capture', side_effect=lambda args: listings.get(Path(args[-1]).name, '')),
              patch.object(android, 'run') as run):
            android.drop_host_search_paths(Path('/py'), Path('/readelf'),
                                           [Path('/b/qemu-system-mips64'), Path('/b/qemu-img'),
                                            Path('/b/tests/unit/test-aio')])
        self.assertEqual(len(run.call_args_list), 1)
        args = run.call_args.args[0]
        self.assertEqual([args[0], *args[3:]], [Path('/py'), Path('/b/qemu-system-mips64'), RUSTLIB])

    def test_no_archive_ships_a_program_with_a_build_host_search_path(self):
        for program in ('qemu-system-mips64', 'qemu-img'):
            with tempfile.TemporaryDirectory() as directory:
                build, work, out = make_build(Path(directory))
                with (patch.object(android, 'run'),
                      patch.object(android, 'capture', side_effect=with_runpath(program, RUSTLIB)),
                      self.assertRaises(ValueError)):
                    android.pack(build, Path('/ndk'), work, 'arm64', out, None)
        # The tests archive takes the unstripped emulator and each test as built.
        for program in ('qemu-system-mips64', *android.PUBLISHED_TESTS):
            with tempfile.TemporaryDirectory() as directory:
                build, work, out = make_build(Path(directory))
                with (patch.object(android, 'capture', side_effect=with_runpath(program, RUSTLIB, 'RPATH')),
                      self.assertRaises(ValueError)):
                    android.pack_tests(android.load_packager(), build, Path('/ndk'), work,
                                       'arm64', out, 'x')

    def test_stripped_emulator_must_keep_the_coroutine_switch(self):
        listing = '0000000000001000 T coroutine_asm_switch\n'
        android.check_symbols_defined(listing, ('coroutine_asm_switch',))
        for lost in ('', '                 U coroutine_asm_switch\n',
                     '0000000000001000 T coroutine_asm_switch_other\n'):
            with self.assertRaises(ValueError, msg=lost):
                android.check_symbols_defined(lost, ('coroutine_asm_switch',))

    def test_strip_keeps_the_symbol_and_fails_the_build_without_it(self):
        with tempfile.TemporaryDirectory() as directory:
            build, work, out = make_build(Path(directory))
            with (patch.object(android, 'run') as run,
                  patch.object(android, 'capture', side_effect=fake_llvm)):
                android.pack(build, Path('/ndk'), work, 'arm64', out, None)
            strips = {call.args[0][-1].name: call.args[0] for call in run.call_args_list}
            self.assertIn('--keep-symbol=coroutine_asm_switch', strips['qemu-system-mips64'])
            self.assertIn('--keep-symbol=coroutine_asm_switch', strips['qemu-system-mips64el'])
            self.assertIn('--keep-symbol=coroutine_asm_switch', strips['qemu-system-ia64'])
            self.assertIn('--keep-symbol=coroutine_asm_switch', strips['qemu-system-i386'])
            self.assertNotIn('--keep-symbol=coroutine_asm_switch', strips['qemu-img'])
            lost = lambda args, **kwargs: '' if args[0].name == 'llvm-nm' else fake_llvm(args)
            with (patch.object(android, 'run'),
                  patch.object(android, 'capture', side_effect=lost),
                  self.assertRaises(ValueError)):
                android.pack(build, Path('/ndk'), work, 'arm64', out, None)

    def test_source_revision_must_match(self):
        android.check_revision('a' * 40, 'a' * 40)
        with self.assertRaises(ValueError):
            android.check_revision('a' * 40, 'b' * 40)
        with self.assertRaises(ValueError):
            android.check_revision('a' * 40, 'a' * 7)

    def test_build_directory_cannot_be_inside_source(self):
        with self.assertRaises(ValueError):
            android.check_work_dir(android.SOURCE / 'build')

    def test_downloaded_wheels_must_match_the_pin(self):
        android.check_digest(b'abc',
                             'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad',
                             'wheel')
        with self.assertRaises(ValueError):
            android.check_digest(b'wrong',
                                 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad',
                                 'wheel')

    def test_elf_machine_must_match_the_requested_abi(self):
        header = 'Class: ELF64\nType: DYN (Shared object file)\nMachine: AArch64\n'
        android.check_elf_header(header, 'arm64')
        with self.assertRaises(ValueError):
            android.check_elf_header(header, 'x86_64')

    def test_elf_requires_android_linker_and_16k_loads(self):
        program = ('[Requesting program interpreter: /system/bin/linker64]\n'
                   '  LOAD 0x000000 0x000000 0x000000 0x100 0x100 R 0x4000\n')
        android.check_program_headers(program)
        with self.assertRaises(ValueError):
            android.check_program_headers(program.replace('0x4000', '0x1000'))
        with self.assertRaises(ValueError):
            android.check_program_headers(program.replace('/system/bin/linker64', '/lib/ld.so'))


if __name__ == '__main__':
    unittest.main()
