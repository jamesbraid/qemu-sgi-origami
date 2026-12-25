#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Compile a Cargo workspace's tests once and run its test binaries in parallel."""

import argparse
import concurrent.futures
import json
import os
import shutil
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path

# Schedule known long-running test binaries first so they overlap with the rest.
SLOW_TARGET_ORDER = {
    'sgi_mgras': 0,
    'fuzz': 1,
    'diagnostic': 2,
    'scanout': 3,
    'consumer': 4,
    'mutation': 5,
    'engine': 6,
    'row_damage': 7,
}


@dataclass(frozen=True)
class TestBinary:
    package: str
    target: str
    executable: str
    manifest_dir: str
    is_lib: bool = False
    extra_args: tuple = ()


def package_name(artifact):
    """Extract the Cargo package name from a compiler-artifact JSON record."""
    pkg_id = artifact.get('package_id', '')
    if ' ' in pkg_id:
        return pkg_id.split(' ', 1)[0]
    if '#' in pkg_id:
        path_part, frag = pkg_id.rsplit('#', 1)
        if '@' in frag:
            return frag.split('@', 1)[0]
        return path_part.rstrip('/').rsplit('/', 1)[-1]
    manifest_path = artifact.get('manifest_path')
    if manifest_path:
        return Path(manifest_path).parent.name
    return artifact.get('target', {}).get('name', 'unknown')


def parse_artifacts(lines):
    """Collect compiled test executables and rendered diagnostics from cargo JSON."""
    diagnostics = []
    seen = set()
    binaries = []
    for raw in lines:
        raw = raw.strip()
        if not raw:
            continue
        try:
            msg = json.loads(raw)
        except json.JSONDecodeError:
            diagnostics.append(raw + '\n')
            continue
        reason = msg.get('reason')
        if reason == 'compiler-message':
            rendered = msg.get('message', {}).get('rendered')
            if rendered:
                diagnostics.append(rendered)
        elif reason == 'compiler-artifact':
            exe = msg.get('executable')
            if not exe or not msg.get('profile', {}).get('test'):
                continue
            if exe in seen:
                continue
            seen.add(exe)
            target = msg.get('target', {})
            manifest_path = msg.get('manifest_path', '')
            manifest_dir = str(Path(manifest_path).parent) if manifest_path else ''
            binaries.append(TestBinary(
                package=package_name(msg),
                target=target.get('name', Path(exe).name),
                executable=exe,
                manifest_dir=manifest_dir,
                is_lib='lib' in target.get('kind', ()),
            ))
    return binaries, diagnostics


def expand_splits(binaries, split_specs):
    """Split a package's lib test binary into matching and --skip invocations."""
    splits = {}
    for spec in split_specs:
        pkg, filt = spec.split(':', 1)
        splits[pkg] = filt
    expanded = []
    for b in binaries:
        filt = splits.get(b.package) if b.is_lib else None
        if filt:
            expanded.append(TestBinary(
                b.package, f'{b.target}[{filt}]', b.executable,
                b.manifest_dir, b.is_lib, (filt,),
            ))
            expanded.append(TestBinary(
                b.package, f'{b.target}[other]', b.executable,
                b.manifest_dir, b.is_lib, ('--skip', filt),
            ))
        else:
            expanded.append(b)
    return expanded


def prioritize(binaries):
    """Order binaries so long-running targets start immediately."""
    return sorted(
        binaries,
        key=lambda b: (
            SLOW_TARGET_ORDER.get(b.target.split('[', 1)[0], 100),
            b.package,
            b.target,
        ),
    )


def default_jobs():
    return max(1, min(4, os.cpu_count() or 1))


def resolve_cargo(cargo_arg):
    """Bypass rustup proxies so subproject rust-toolchain files are not picked up."""
    cargo_path = Path(cargo_arg)
    if cargo_path.resolve().name == 'rustup' or cargo_path.with_name('rustup').exists():
        rustup = shutil.which('rustup', path=str(cargo_path.parent)) or shutil.which('rustup')
        if rustup:
            proc = subprocess.run(
                [rustup, 'which', 'cargo'],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                return proc.stdout.strip()
    return cargo_arg


def toolchain_env(cargo):
    """Build an environment pinned to the resolved toolchain bin directory."""
    env = os.environ.copy()
    env['CARGO'] = cargo
    cargo_bin = Path(cargo).parent
    if str(cargo_bin) and str(cargo_bin) != '.':
        env['PATH'] = str(cargo_bin) + os.pathsep + env.get('PATH', '')
        for var, tool in (('RUSTC', 'rustc'), ('RUSTDOC', 'rustdoc')):
            candidate = cargo_bin / tool
            if candidate.is_file():
                env.setdefault(var, str(candidate))
    return env


def compile_workspace(args, cargo, base_env):
    cmd = [
        cargo, 'test', '--profile', args.profile, '--locked',
        '--workspace', '--no-run',
        '--message-format=json-diagnostic-rendered-ansi',
        '--manifest-path', args.manifest_path,
        '--target-dir', args.target_dir,
        *(f'--features={f}' for f in args.features),
    ]
    proc = subprocess.run(cmd, env=base_env, stdout=subprocess.PIPE, text=True)
    binaries, diagnostics = parse_artifacts(proc.stdout.splitlines())
    if diagnostics:
        sys.stderr.write(''.join(diagnostics))
    if proc.returncode != 0:
        return None, proc.returncode
    return prioritize(expand_splits(binaries, args.split_lib)), 0


def run_binary(binary, base_env, serial_pkgs, default_threads, print_lock):
    env = base_env.copy()
    if binary.manifest_dir:
        env['CARGO_MANIFEST_DIR'] = binary.manifest_dir
    if binary.package in serial_pkgs:
        env['RUST_TEST_THREADS'] = '1'
    else:
        env.setdefault('RUST_TEST_THREADS', str(default_threads))
    t0 = time.monotonic()
    proc = subprocess.run(
        # Or a GPU test's skip message is swallowed with its pass.
        [binary.executable, '--show-output', *binary.extra_args],
        cwd=binary.manifest_dir or None,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    elapsed = time.monotonic() - t0
    with print_lock:
        print(f'=== {binary.package}/{binary.target} ({elapsed:.2f}s) ===',
              flush=True)
        if proc.stdout:
            sys.stdout.write(proc.stdout)
            if not proc.stdout.endswith('\n'):
                sys.stdout.write('\n')
        sys.stdout.flush()
    return binary, proc.returncode, elapsed, proc.stdout


def run_doctests(args, cargo, base_env):
    cmd = [
        cargo, 'test', '--profile', args.profile, '--locked',
        '--workspace', '--doc',
        '--manifest-path', args.manifest_path,
        '--target-dir', args.target_dir,
        *(f'--features={f}' for f in args.features),
    ]
    return subprocess.run(cmd, env=base_env).returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cargo', required=True)
    parser.add_argument('--manifest-path', required=True)
    parser.add_argument('--target-dir', required=True)
    parser.add_argument('--profile', default='test-release')
    parser.add_argument('--jobs', type=int, default=default_jobs())
    parser.add_argument('--threads', type=int, default=default_jobs())
    parser.add_argument('--serial-pkg', action='append', default=[])
    parser.add_argument('--split-lib', action='append', default=[])
    parser.add_argument('--features', action='append', default=[])
    args = parser.parse_args(argv)

    cargo = resolve_cargo(args.cargo)
    base_env = toolchain_env(cargo)
    binaries, rc = compile_workspace(args, cargo, base_env)
    if rc != 0:
        return rc

    serial_pkgs = set(args.serial_pkg)
    print_lock = threading.Lock()
    failures = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futures = [
            pool.submit(
                run_binary, b, base_env, serial_pkgs, max(1, args.threads), print_lock
            )
            for b in binaries
        ]
        for fut in concurrent.futures.as_completed(futures):
            binary, code, elapsed, output = fut.result()
            if code != 0:
                failures.append((binary, code, elapsed, output))

    doc_rc = run_doctests(args, cargo, base_env)
    if failures:
        sys.stderr.write('\nFailed test binaries:\n')
        for binary, code, elapsed, output in failures:
            sys.stderr.write(
                f'--- {binary.package}/{binary.target} (exit {code}, {elapsed:.2f}s) ---\n'
            )
            if output:
                sys.stderr.write(output)
                if not output.endswith('\n'):
                    sys.stderr.write('\n')
        return 1
    return doc_rc


if __name__ == '__main__':
    raise SystemExit(main())
