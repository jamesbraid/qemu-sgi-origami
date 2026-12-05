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
    (build / 'tests/unit').mkdir(parents=True)
    for test in android.PUBLISHED_TESTS:
        (build / 'tests/unit' / test).write_bytes(b'\x7fELF' + test.encode())
    return build, work, out


class AndroidBuild(unittest.TestCase):
    def test_configure_keeps_android_runtime_dynamic(self):
        args = android.configure_args(Path('/ndk'), 'arm64')
        self.assertIn('--target-list=mips64-softmmu', args)
        self.assertIn('--with-devices-mips64=android', args)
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
                patch.object(android, 'capture', side_effect=['', revision, '{}', 'clang', 'ninja']),
                patch.object(android, 'run') as run,
            ):
                android.build(Path('/ndk'), work, 'arm64', 2, False, revision,
                              'sgi-origami 11.1.50-1-2-gabcdef0123')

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
            for name in ('bin/qemu-system-mips64', 'bin/qemu-img',
                         'bin/qemu-sgi-machine-init', 'licenses/glib.copyright',
                         'licenses/qemu.COPYING', 'android-build-receipt.json'):
                self.assertIn(name, names)
            self.assertNotIn('lib/libc++_shared.so', names)

    def test_tests_archive_holds_the_unstripped_emulator_tests_and_checksums(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            build, work, out = make_build(root)
            ndk = root / 'ndk'
            libcxx = ndk / 'toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android'
            libcxx.mkdir(parents=True)
            (libcxx / 'libc++_shared.so').write_bytes(b'\x7fELFlib')
            def with_libcxx(args, **kwargs):
                text = fake_llvm(args)
                return text + ' 0x1 (NEEDED) Shared library: [libc++_shared.so]\n' if args[1] == '-dW' else text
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
                         'qemu-system-mips64-unstripped', *android.PUBLISHED_TESTS):
                self.assertIn(name, names)
            self.assertEqual(sorted(line.split('  ')[1] for line in sums.splitlines()), sorted(files))
            self.assertIn(hashlib.sha256(emulator).hexdigest() + '  qemu-system-mips64-unstripped', sums)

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
