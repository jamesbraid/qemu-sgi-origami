#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# Unpack a macOS release archive and check that its programs run.
#
#   scripts/ci/run-macos-archive.sh ARCHIVE
set -e
archive=$1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$(dirname "$archive")"
archive=$PWD/$(basename "$archive")
cd "$tmp"
mkdir unpacked
tar -xzf "$archive" -C unpacked
test -f unpacked/licenses/sgi-gpu.THIRD-PARTY-NOTICES.txt
test -f unpacked/licenses/ipxe.txt
test -f unpacked/share/qemu/pxe-eepro100.rom
ls unpacked/licenses/rust.*
unpacked/bin/qemu-system-mips64 --version
unpacked/bin/qemu-img --version
unpacked/bin/qemu-system-mips64 -M help | tee machines.txt
grep -qw octane2 machines.txt
# The O2 needs the Rust devices; a build without them lacks it.
grep -qw o2 machines.txt
unpacked/bin/qemu-system-mips64 -L help
unpacked/bin/qemu-system-mips64el --version
unpacked/bin/qemu-system-ia64 --version
unpacked/bin/qemu-system-ia64 -M help | tee ia64-machines.txt
grep -qw prism ia64-machines.txt
grep -qw altix350 ia64-machines.txt
unpacked/bin/qemu-system-i386 --version
unpacked/bin/qemu-system-i386 -M help | tee i386-machines.txt
grep -qw visws320 i386-machines.txt
grep -qw visws540 i386-machines.txt
quit() { printf '%s\n' '{"execute":"qmp_capabilities"}' '{"execute":"quit"}'; }
head -c 4096 /dev/zero > magnum.bin
quit | unpacked/bin/qemu-system-mips64el -M magnum -bios magnum.bin -S \
    -display none -monitor none -serial none -qmp stdio
quit | unpacked/bin/qemu-system-ia64 -M none -S -display none -monitor none \
    -serial none -qmp stdio
# The default network card needs its boot ROM from the archive.
for m in visws320 visws540; do
    quit | unpacked/bin/qemu-system-i386 -M "$m" -S -display none -monitor none \
        -serial none -qmp stdio
done
quit | unpacked/bin/qemu-system-mips64 -M none -S -display none -monitor none \
    -serial none -qmp stdio -vnc 127.0.0.1:0,to=99,password=on
quit | unpacked/bin/qemu-system-mips64 -M none -S -display none -monitor none \
    -serial none -qmp stdio -object tls-creds-anon,id=tc0,endpoint=server \
    -vnc 127.0.0.1:0,to=99,tls-creds=tc0
quit | unpacked/bin/qemu-system-mips64 -M none -S -display none -monitor none \
    -serial none -qmp stdio -accel qtest -cpu R10000 \
    -device sgi-bic-board-interface-fixture,id=bic,identity=0xc000
unpacked/bin/qemu-img create -f luks --object secret,id=s,data=pw \
    -o key-secret=s test.luks 1M
