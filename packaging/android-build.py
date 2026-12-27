#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Build the Android SGI programs in a prepared Linux build container.

With --output-dir it also packs them into sgi-origami-<version>-android-<arch>
.tar.gz, laid out as sgi-package.py lays out the other archives, plus the
NDK's libc++_shared.so in lib/ for the programs that import it.
"""

import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parent
TRIPLETS = {'arm64': 'arm64-android', 'x86_64': 'x64-android'}
COMPILERS = {'arm64': 'aarch64-linux-android', 'x86_64': 'x86_64-linux-android'}
PROGRAMS = ('qemu-system-mips64', 'qemu-system-mips64el',
            'qemu-system-ia64', 'qemu-system-i386',
            'qemu-img', 'tools/sgi/qemu-sgi-machine-init')
# Compiled on the build host, so the programs only cross-build the unit tests.
UNIT_TESTS = ('test-shm-alloc', 'test-scsi-status', 'test-aaudio',
              'test-coroutine', 'test-thread-pool', 'test-aio',
              'test-aio-multithread', 'test-block-iothread')
# Symbols a stripped program must keep; the build checks they survive.
KEEP_SYMBOLS = {'qemu-system-mips64': ('coroutine_asm_switch',),
                'qemu-system-mips64el': ('coroutine_asm_switch',),
                'qemu-system-ia64': ('coroutine_asm_switch',),
                'qemu-system-i386': ('coroutine_asm_switch',)}
# Published with the unstripped emulator for running on a device.
PUBLISHED_TESTS = ('test-coroutine', 'test-thread-pool', 'test-aio',
                   'test-aio-multithread', 'test-block-iothread')
HOST_LIBRARIES = {'libc.so', 'libm.so', 'libdl.so', 'libz.so', 'libaaudio.so',
                  'libc++_shared.so', 'libandroid.so'}
NDK_REVISION = '28.2.13676358'
WHEELS = {
    'setuptools': ('84.2.1', 'setuptools-84.2.1-py3-none-any.whl',
                   'ca140b45d5325a9478f880e351484f62fef15f336462e449ca0c03c873d589c2'),
    'wheel': ('0.48.0', 'wheel-0.48.0-py3-none-any.whl',
              '3217dcc807155e45db462d7ef2431f5ddda0d7273b700d05a67b271ceb1287ab'),
    'pip': ('26.3', 'pip-26.3-py3-none-any.whl',
            'f3b60b20ffaadd4415ed7957212a38ac63fa4c5fa375bd0f4a797777940fad13'),
    'packaging': ('26.4', 'packaging-26.4-py3-none-any.whl',
                  '81383611a09c1bc0b08b76e0fd5829d7c6824c65b27a6aee339da133f4233ea2'),
}


def configure_args(ndk, arch='arm64'):
    tools = ndk / 'toolchains/llvm/prebuilt/linux-x86_64/bin'
    compiler = tools / (COMPILERS[arch] + '30-clang')
    return [str(SOURCE / 'configure'), '--cross-prefix=',
            # ia64's default device set has no CAN controller, so it needs no android set.
            '--target-list=mips64-softmmu,mips64el-softmmu,ia64-softmmu,i386-softmmu',
            '--with-devices-mips64=android', '--with-devices-mips64el=android',
            '--with-devices-i386=android',
            f'--cc={compiler}', f'--cxx={compiler}++', '--host-cc=cc',
            '--extra-ldflags=-Wl,-z,max-page-size=16384',
            '--with-coroutine=asm', '--enable-rust',
            '--disable-docs', '--enable-tests', '--enable-werror', '--enable-chd',
            # Its cargo build targets the build machine, not the device.
            '--disable-dsp56300-jit', '--disable-sdl', '--enable-slirp', '--enable-tools',
            '--disable-vhost-user', '--disable-vhost-user-blk-server',
            '--disable-libvduse', '--disable-vduse-blk-export',
            '--disable-virtfs', '--disable-gio', '--audio-drv-list=aaudio']


def check_needed(needed):
    unexpected = set(needed) - HOST_LIBRARIES
    if unexpected:
        raise ValueError('unexpected shared libraries: ' + ', '.join(sorted(unexpected)))


def check_elf_header(header, arch):
    machine = {'arm64': 'AArch64', 'x86_64': 'Advanced Micro Devices X86-64'}[arch]
    fields = dict(line.strip().split(':', 1) for line in header.splitlines() if ':' in line)
    if (fields.get('Class', '').strip() != 'ELF64' or
            not fields.get('Type', '').strip().startswith('DYN ') or
            fields.get('Machine', '').strip() != machine):
        raise ValueError(f'ELF does not match the {arch} Android ABI')


def check_program_headers(headers):
    if '[Requesting program interpreter: /system/bin/linker64]' not in headers:
        raise ValueError('ELF does not use the Android 64-bit linker')
    loads = [line for line in headers.splitlines() if line.lstrip().startswith('LOAD ')]
    if not loads or any(int(line.split()[-1], 16) < 0x4000 for line in loads):
        raise ValueError('ELF load segments do not support 16 KiB alignment')


def host_search_paths(dynamic):
    """The RPATH/RUNPATH entries in llvm-readelf -d output that leave the program's own directory."""
    entries = (entry for found in re.findall(r'\((?:RPATH|RUNPATH)\).*?\[(.*?)\]', dynamic)
               for entry in found.split(':'))
    return [entry for entry in entries
            if entry and entry != '$ORIGIN' and not entry.startswith('$ORIGIN/')]


def check_search_paths(dynamic, name):
    """Raise if the program would search a directory of the machine that built it."""
    host = host_search_paths(dynamic)
    if host:
        raise ValueError(f'{name} has a build-host library search path: ' + ':'.join(host))


# Meson's own ELF editor, the one `meson install` runs, from the build's venv.
DROP_SEARCH_PATHS = (
    'import sys; from mesonbuild.scripts.depfixer import fix_elf; '
    "fix_elf(sys.argv[1], {p.encode() for p in sys.argv[2:]}, b'', False)")


def drop_host_search_paths(python, readelf, paths):
    """Edit the build host's directories out of each program's RUNPATH.

    rustc links the emulator and Meson gives it rustc's library directory.
    """
    for path in paths:
        host = host_search_paths(capture([readelf, '-dW', path]))
        if host:
            run([python, '-c', DROP_SEARCH_PATHS, path, *host])


def check_symbols_defined(listing, symbols):
    """Raise unless llvm-nm's `listing` defines every one of `symbols`."""
    defined = {line.split()[-1] for line in listing.splitlines()
               if len(line.split()) == 3 and line.split()[1] != 'U'}
    missing = set(symbols) - defined
    if missing:
        raise ValueError('stripped program lost: ' + ', '.join(sorted(missing)))


def run(args, *, cwd=None, env=None):
    subprocess.run([str(a) for a in args], cwd=cwd, env=env, check=True)


def capture(args, *, cwd=None):
    return subprocess.check_output([str(a) for a in args], cwd=cwd, text=True)


def ensure_vcpkg(root, pin):
    if not root.exists():
        root.mkdir(parents=True)
        run(['git', 'init', '-q'], cwd=root)
        run(['git', 'remote', 'add', 'origin', 'https://github.com/microsoft/vcpkg.git'], cwd=root)
        run(['git', 'fetch', '--depth=1', 'origin', pin], cwd=root)
        run(['git', 'checkout', '--detach', 'FETCH_HEAD'], cwd=root)
    if capture(['git', 'rev-parse', 'HEAD'], cwd=root).strip() != pin:
        raise ValueError(f'{root} is not at pinned vcpkg revision {pin}')
    if capture(['git', 'status', '--porcelain'], cwd=root).strip():
        raise ValueError(f'{root} has uncommitted changes')
    tool = root / 'vcpkg'
    if not tool.is_file():
        run(['sh', root / 'bootstrap-vcpkg.sh', '-disableMetrics'], cwd=root)
    return tool



def check_digest(payload, expected, name):
    if hashlib.sha256(payload).hexdigest() != expected:
        raise ValueError(f'checksum mismatch for {name}')


def prepare_wheels(directory):
    directory.mkdir(parents=True, exist_ok=True)
    for package, (version, filename, expected) in WHEELS.items():
        path = directory / filename
        if not path.is_file():
            with urllib.request.urlopen(f'https://pypi.org/pypi/{package}/{version}/json') as response:
                metadata = json.load(response)
            item = next((item for item in metadata['urls'] if item['filename'] == filename), None)
            if not item or item['digests']['sha256'] != expected:
                raise ValueError(f'PyPI metadata does not match pinned {filename}')
            with urllib.request.urlopen(item['url']) as response:
                payload = response.read()
            check_digest(payload, expected, filename)
            path.write_bytes(payload)
        check_digest(path.read_bytes(), expected, filename)


def check_revision(actual, expected):
    if not re.fullmatch(r'[0-9a-f]{40}', expected) or actual != expected:
        raise ValueError('QEMU HEAD does not match the requested full revision')


def check_work_dir(work):
    if work.resolve().is_relative_to(SOURCE.resolve()):
        raise ValueError('work directory must be outside the QEMU source tree')


def check_ndk(ndk):
    properties = (ndk / 'source.properties').read_text(encoding='utf-8')
    if not re.search(r'^Pkg\.Revision\s*=\s*' + re.escape(NDK_REVISION) + r'\s*$',
                     properties, re.MULTILINE):
        raise ValueError(f'expected Android NDK r28c ({NDK_REVISION})')


def build(ndk, work, arch, jobs, allow_dirty, revision, pkgversion):
    check_work_dir(work)
    check_ndk(ndk)
    status = capture(['git', '-C', SOURCE, 'status', '--porcelain', '--untracked-files=normal'])
    if status and not allow_dirty:
        raise ValueError('QEMU worktree is dirty; commit it or use --allow-dirty for a diagnostic')
    if status:
        print('android-build: dirty source is diagnostic only', file=sys.stderr)
    commit = capture(['git', '-C', SOURCE, 'rev-parse', 'HEAD']).strip()
    check_revision(commit, revision)
    pin = (HERE / 'vcpkg-commit').read_text(encoding='utf-8').strip()
    work.mkdir(parents=True, exist_ok=True)
    cache = work / 'binary-cache'
    cache.mkdir(exist_ok=True)
    vcpkg = ensure_vcpkg(work / 'vcpkg', pin)
    prefix = work / 'installed' / TRIPLETS[arch]
    env = dict(os.environ, ANDROID_NDK_HOME=str(ndk), VCPKG_DISABLE_METRICS='1',
               VCPKG_DEFAULT_BINARY_CACHE=str(cache), VCPKG_MAX_CONCURRENCY=str(jobs))
    run([vcpkg, 'install', f'glib:{TRIPLETS[arch]}', f'pixman:{TRIPLETS[arch]}',
         f'--x-install-root={work / "installed"}'], cwd=vcpkg.parent, env=env)
    wheels = work / 'python-wheels'
    prepare_wheels(wheels)
    tools = ndk / 'toolchains/llvm/prebuilt/linux-x86_64/bin'
    # Decodetree iterates a set when it emits decoder code.
    env.update(PYTHONHASHSEED='0', PIP_NO_INDEX='1', PIP_FIND_LINKS=str(wheels), PKG_CONFIG_LIBDIR=str(prefix / 'lib/pkgconfig'),
               MESON_PACKAGE_CACHE_DIR=str(work / 'meson-package-cache'),
               AR=str(tools / 'llvm-ar'), NM=str(tools / 'llvm-nm'),
               STRIP=str(tools / 'llvm-strip'),
               # bindgen's libclang reads the host's headers without the NDK's.
               BINDGEN_EXTRA_CLANG_ARGS='--sysroot=' + str(tools.parent / 'sysroot'))
    # The cc crate, which the GPU library's dependencies use, looks for the
    # NDK's compilers under the Rust target's name.
    key = COMPILERS[arch].replace('-', '_')
    clang = tools / (COMPILERS[arch] + '30-clang')
    env.update({'CC_' + key: str(clang), 'CXX_' + key: str(clang) + '++',
                'AR_' + key: str(tools / 'llvm-ar'),
                'CARGO_TARGET_' + key.upper() + '_LINKER': str(clang)})
    env.pop('PKG_CONFIG_PATH', None)
    env.pop('PKG_CONFIG_SYSROOT_DIR', None)
    build_dir = work / ('qemu-' + arch)
    build_dir.mkdir(exist_ok=True)
    args = [*configure_args(ndk, arch), f'--with-pkgversion={pkgversion}']
    run(args, cwd=build_dir, env=env)
    run(['ninja', '-C', build_dir, '-j', str(jobs), *PROGRAMS,
         *('tests/unit/' + name for name in UNIT_TESTS),
         'tests/qtest/display-shm-test', 'tests/qtest/sgi-rad1-pci-test',
         'tests/qtest/libaaudio-inject.so',
         'subprojects/libslirp-v4.8.0/androiddnstest'], env=env)
    python = build_dir / 'pyvenv/bin/python'
    drop_host_search_paths(python, tools / 'llvm-readelf',
                           [*(build_dir / name for name in PROGRAMS),
                            *(build_dir / 'tests/unit' / name for name in UNIT_TESTS)])
    dependencies = []
    status_file = work / 'installed/vcpkg/status'
    for paragraph in status_file.read_text(encoding='utf-8').split('\n\n'):
        fields = dict(line.split(': ', 1) for line in paragraph.splitlines() if ': ' in line)
        if fields.get('Status') == 'install ok installed':
            dependencies.append({key: fields[key] for key in
                                 ('Package', 'Version', 'Port-Version', 'Architecture', 'Abi')
                                 if key in fields})
    python_info = capture([python, '-c',
        'import importlib.metadata as m,json,sys; '
        'print(json.dumps({"python":sys.version, **{n:m.version(n) for n in '
        '["meson","pycotap","qemu.qmp","setuptools","wheel","pip","packaging"]}}))'])
    receipt = {'qemu_commit': commit, 'dirty': bool(status), 'vcpkg_commit': pin,
               'ndk_revision': NDK_REVISION, 'triplet': TRIPLETS[arch],
               'dependencies': dependencies, 'configure': args,
               'host_python': json.loads(python_info),
               'python_hash_seed': env['PYTHONHASHSEED'],
               'compiler': capture([tools / 'clang', '--version']).splitlines()[0],
               'ninja': capture(['ninja', '--version']).strip(),
               'tests': 'cross-compiled, not run', 'programs': {}}
    for name in PROGRAMS:
        path = build_dir / name
        elf_header = capture([tools / 'llvm-readelf', '-hW', path])
        dynamic = capture([tools / 'llvm-readelf', '-dW', path])
        headers = capture([tools / 'llvm-readelf', '-lW', path])
        needed = re.findall(r'Shared library: \[(.*?)\]', dynamic)
        check_needed(needed)
        check_search_paths(dynamic, name)
        check_elf_header(elf_header, arch)
        check_program_headers(headers)
        with path.open('rb') as binary:
            digest = hashlib.file_digest(binary, 'sha256').hexdigest()
        receipt['programs'][name] = {'sha256': digest, 'needed': needed}
    (build_dir / 'android-build-receipt.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print(build_dir)
    return build_dir


def load_packager():
    spec = importlib.util.spec_from_file_location('sgi_package', HERE / 'sgi-package.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def copy_libcxx(llvm, arch, stage):
    """Copy libc++_shared.so and its licence; the NDK has no LICENSE.TXT, its NOTICE has the texts."""
    notice = llvm / 'NOTICE'
    text = notice.read_text(encoding='utf-8', errors='replace') if notice.is_file() else ''
    if 'The libc++ library is dual licensed' not in text:
        raise ValueError(f'{notice} is missing or does not carry the libc++ licence')
    (stage / 'lib').mkdir(exist_ok=True)
    (stage / 'licenses').mkdir(exist_ok=True)
    shutil.copy2(llvm / 'sysroot/usr/lib' / COMPILERS[arch] / 'libc++_shared.so', stage / 'lib')
    shutil.copy2(notice, stage / 'licenses/libc++.NOTICE')


def rust_sysroot():
    return Path(capture(['rustc', '--print', 'sysroot']).strip())


def copy_licences(sgi, build_dir, work, arch, licences):
    licences.mkdir(exist_ok=True)
    for source, target in sgi.LICENSE_FILES:
        shutil.copy2(SOURCE / source, licences / target)
    for source, target in sgi.used_subproject_licences(build_dir):
        shutil.copy2(source, licences / target)
    sgi.copy_gpu_notices(build_dir, licences)
    sgi.copy_rust_licences(rust_sysroot(), licences, 'rust')
    # Not sgi.copy_library_licences, which insists on the desktop libraries.
    for notice in sorted((work / 'installed' / TRIPLETS[arch] / 'share').glob('*/copyright')):
        if not notice.parent.name.startswith('vcpkg-'):
            shutil.copy2(notice, licences / f'{notice.parent.name}.copyright')


def pack(build_dir, ndk, work, arch, output_dir, tag):
    """Write the archive of a finished build; return its path."""
    sgi = load_packager()
    try:
        return pack_files(sgi, build_dir, ndk, work, arch, output_dir, tag)
    except sgi.PackageError as error:
        raise ValueError(str(error)) from None


def pack_files(sgi, build_dir, ndk, work, arch, output_dir, tag):
    label = (sgi.parse_tag(tag, sgi.source_version()) if tag else
             sgi.development_label(sgi.source_version(), sgi.git_commit(None)))
    llvm = ndk / 'toolchains/llvm/prebuilt/linux-x86_64'
    stage = work / ('stage-' + arch)
    if stage.exists():
        shutil.rmtree(stage)
    (stage / 'bin').mkdir(parents=True)
    receipt = json.loads((build_dir / 'android-build-receipt.json').read_text(encoding='utf-8'))
    for name in PROGRAMS:
        target = stage / 'bin' / Path(name).name
        shutil.copy2(build_dir / name, target)
        keep = KEEP_SYMBOLS.get(target.name, ())
        run([llvm / 'bin/llvm-strip', *('--keep-symbol=' + name for name in keep), target])
        check_search_paths(capture([llvm / 'bin/llvm-readelf', '-dW', target]), name)
        if keep:
            check_symbols_defined(capture([llvm / 'bin/llvm-nm', '--defined-only', target]), keep)
        with target.open('rb') as binary:
            receipt['programs'][name]['stripped_sha256'] = hashlib.file_digest(binary, 'sha256').hexdigest()
    sgi.copy_roms('android', stage)
    copy_licences(sgi, build_dir, work, arch, stage / 'licenses')
    if any('libc++_shared.so' in program['needed'] for program in receipt['programs'].values()):
        copy_libcxx(llvm, arch, stage)
    (stage / 'android-build-receipt.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    target = output_dir / f'sgi-origami-{label}-android-{arch}.tar.gz'
    sgi.write_archive('android', stage, target, sgi.source_epoch())
    print(f'{target} ({target.stat().st_size} bytes)')
    pack_tests(sgi, build_dir, ndk, work, arch, output_dir, label)
    return target


def sha256_file(path):
    with path.open('rb') as binary:
        return hashlib.file_digest(binary, 'sha256').hexdigest()


def pack_tests(sgi, build_dir, ndk, work, arch, output_dir, label):
    """Write the archive of the unstripped emulator and the device tests."""
    llvm = ndk / 'toolchains/llvm/prebuilt/linux-x86_64'
    stage = work / ('stage-tests-' + arch)
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)
    files = {'qemu-system-mips64-unstripped': build_dir / 'qemu-system-mips64',
             **{name: build_dir / 'tests/unit' / name for name in PUBLISHED_TESTS}}
    needed = set()
    for name, source in files.items():
        check_elf_header(capture([llvm / 'bin/llvm-readelf', '-hW', source]), arch)
        check_program_headers(capture([llvm / 'bin/llvm-readelf', '-lW', source]))
        dynamic = capture([llvm / 'bin/llvm-readelf', '-dW', source])
        libraries = re.findall(r'Shared library: \[(.*?)\]', dynamic)
        check_needed(libraries)
        check_search_paths(dynamic, name)
        needed.update(libraries)
        shutil.copy2(source, stage / name)
    check_symbols_defined(capture([llvm / 'bin/llvm-nm', '--defined-only',
                                   stage / 'qemu-system-mips64-unstripped']),
                          KEEP_SYMBOLS['qemu-system-mips64'])
    copy_licences(sgi, build_dir, work, arch, stage / 'licenses')
    if 'libc++_shared.so' in needed:
        copy_libcxx(llvm, arch, stage)
    shutil.copy2(HERE / 'android-tests-README.md', stage / 'README.md')
    sums = ''
    for rel, path in sgi.tree_entries(stage):
        if path:
            sums += f'{sha256_file(path)}  {rel}\n'
    (stage / 'SHA256SUMS').write_text(sums, encoding='utf-8')
    target = output_dir / f'sgi-origami-{label}-android-{arch}-tests.tar.gz'
    sgi.write_archive('android', stage, target, sgi.source_epoch())
    print(f'{target} ({target.stat().st_size} bytes)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ndk', type=Path, required=True)
    parser.add_argument('--work-dir', type=Path, required=True)
    parser.add_argument('--arch', choices=TRIPLETS, required=True)
    parser.add_argument('--revision', required=True, help='expected full QEMU commit')
    parser.add_argument('--jobs', type=int, default=4)
    parser.add_argument('--allow-dirty', action='store_true')
    parser.add_argument('--output-dir', type=Path, help='also write the archive here')
    parser.add_argument('--tag', help='release tag, sgi-origami-<VERSION>-<n>; without it the archive is a development build')
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    sgi = load_packager()
    try:
        pkgversion = sgi.package_version(args.tag, sgi.source_version(),
                                         sgi.git_commit(None))
        build_dir = build(args.ndk.resolve(), args.work_dir.resolve(), args.arch, args.jobs,
                          args.allow_dirty, args.revision, pkgversion)
        if args.output_dir:
            pack(build_dir, args.ndk.resolve(), args.work_dir.resolve(), args.arch,
                 args.output_dir.resolve(), args.tag)
    except (OSError, ValueError, subprocess.CalledProcessError, sgi.PackageError) as error:
        print(f'android-build: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
