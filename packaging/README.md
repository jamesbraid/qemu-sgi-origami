<!-- SPDX-License-Identifier: BSD-3-Clause -->

# SGI release packaging

`sgi-package.py` builds the programs the SGI machines need and packs them
into one archive per OS. Everything for it lives in this directory so that
merging upstream QEMU never touches it.

## Archive

`sgi-origami-<version>-<platform>.tar.gz` (Windows: `.zip`), with
`<platform>` one of `linux-x86_64`, `linux-arm64`, `macos-arm64`,
`macos-x86_64`, `windows-x86_64`, `windows-arm64` and
`<version>` the release tag without its `sgi-origami-` prefix, for example
`sgi-origami-11.1.50-1-linux-x86_64.tar.gz`. There is no wrapping directory:

```
bin/qemu-system-mips64[.exe]
bin/qemu-system-mips64el[.exe]   not in the Android archive
bin/qemu-system-ia64[.exe]
bin/qemu-system-i386[.exe]
bin/qemu-img[.exe]
bin/qemu-sgi-machine-init[.exe]
bin/*.dll                        Windows only
share/qemu/keymaps/
share/qemu/pxe-eepro100.rom
share/qemu/kvmvapic.bin          Linux only
licenses/
```

It carries no machine firmware. `pxe-eepro100.rom` is iPXE, the boot ROM of the
Visual Workstation's network card, without which QEMU does not start the
machine. It is GPL: `licenses/ipxe.txt` names its source, which the release
workflow attaches to the release. `qemu-system-mips64el` runs the little-endian
Magnum, `qemu-system-ia64` the Itanium machines (Prism and Altix), and
`qemu-system-i386` the Visual Workstation 320 and 540. Every emulator's
`--version` ends with `(sgi-origami <version>)` on every platform, Android
included. A build without `--tag` reports the last release plus its distance
from it and its commit, as
`git describe --tags --long --abbrev=10 --match 'sgi-origami-*'` gives them:
`(sgi-origami 11.1.90-6-12-gabcdef1234)`. The build needs the release tags and
history, so a shallow checkout stops with an error.

Release tags are `sgi-origami-<QEMU VERSION>-<n>`, where `<QEMU VERSION>` is
the tree's `VERSION` file and `<n>` counts releases on that line. The script
refuses a tag whose version differs from the tree's. Without `--tag` it
builds a development archive named after the commit.

The tag message is the release body. [RELEASING.md](../RELEASING.md) gives its
format.

### Licences and sources

Every library the archive contains is linked statically, under the licences
in `licenses/`:

- The vcpkg libraries, at the versions the manifest pins at the commit in
  `vcpkg-commit`: GLib 2.90.0, pixman 0.46.4, SDL 2.32.10, GnuTLS 3.8.13, with
  nettle 4.0, GMP 6.3.0, libtasn1 4.19.0, libidn2 2.3.7 and libunistring 1.2
  under it, and the smaller ones they pull in (zlib, libffi, PCRE2, libpng,
  gettext). Each library's copyright file is `licenses/<library>.copyright`.
  Where vcpkg's file leaves out a licence the library is offered under,
  `packaging/licenses/` holds the replacement (nettle and libunistring).
- The Rust crates of QEMU's Rust devices, linked statically from the
  `subprojects/` crate wraps: each crate's licence files are
  `licenses/<crate>-<version>.LICENSE*`, and the standard library's texts are
  `licenses/rust.*`.
- Windows with the GPU back end: the DirectX Shader Compiler, whose
  `dxcompiler.dll` and `dxil.dll` sit in `bin/` beside the emulator and whose
  texts are `licenses/dxc.*`. wgpu loads them at run time and falls back to
  Windows' older FXC compiler without them. The release is pinned, with the
  SHA-256 of its zip, in `dxc.json`; static DXC is MSVC-only.
- Linux: libstdc++, which the CHD library's C++ links with
  `-static-libstdc++`. Its texts are `licenses/libstdc++.copyright` and
  `licenses/libstdc++.GPL-3`.
- Windows: the MinGW runtime the programs are linked with, libstdc++, libgcc
  and winpthreads, whose texts are `licenses/libstdc++.*`, `licenses/libgcc.*`
  and `licenses/winpthreads.COPYING`. A runtime DLL the programs import is
  also copied into `bin/`. The Rust standard library the Rust devices link
  statically has its texts in `licenses/rust.*`: the toolchain's licence
  templates, and `rust.COPYRIGHT-library.html`, which names the copyright
  holders that fill them. MSYS2's copy leaves out the crates the standard
  library vendors, so the Windows archives carry the official file of the same
  Rust version, pinned with its SHA-256 in `rust-notices.json`; a build with
  another rustc refuses at its start until the pin's version, url, sha256 and
  member are bumped together.

`licence-manifest.json` lists every text each platform's archive ships. It is
a closed set: `check-archive-licences.py` fails the release `licences` job on a
text the manifest does not name or one it names that is missing, so a new
library or crate fails until its text is added to the manifest.

When the build links the GPU back end (`rust/sgi-gpu`), the licence texts of
its Rust crates are in `licenses/sgi-gpu.THIRD-PARTY-NOTICES.txt`, copied from
`rust/sgi-gpu/THIRD-PARTY-NOTICES.txt`. `scripts/ci/sgi-rust-licences.py`
generates that file with cargo-about, and CI fails on a crate whose licence
`rust/about.toml` does not accept or on a stale file. The crates of QEMU's own
Rust devices come from the meson wraps instead, which the subproject licence
step covers.

Sources for each are the upstream tarballs the vcpkg ports download, with
URLs and SHA-512 checksums in each port's `portfile.cmake` (see
`https://github.com/microsoft/vcpkg/tree/<vcpkg-commit>/ports/<port>`). GCC's
source for libstdc++ and libgcc is at https://gcc.gnu.org/mirrors.html. The
MSYS2 packages
the Windows build installs are built from the recipes in
https://github.com/msys2/MINGW-packages, and winpthreads comes from
`mingw-w64-libraries/winpthreads` in https://github.com/mingw-w64/mingw-w64.

## Building

GLib, pixman, SDL 2 and GnuTLS (with the nettle, GMP and other libraries
it needs) come from vcpkg, built statically from `vcpkg.json`
at the commit in `vcpkg-commit`, with the triplets in `triplets/` (Linux
uses vcpkg's own `x64-linux-release`). QEMU's configure arguments are in
`configure-flags.json`, which `scripts/ci/sgi-check windows` also reads.
The libraries are linked statically, under the licences in the archive's
`licenses/`; their sources are the vcpkg ports at the commit in
`vcpkg-commit`. Each platform builds natively and needs network access for vcpkg and for
Meson's bundled libslirp and CHD library.

Linux, in a container, so the glibc floor is the image's (Debian 12, glibc
2.36). The image is multi-architecture, so the same commands build the
`linux-arm64` archive on an arm64 host:

```sh
docker build -t sgi-package -f packaging/debian-bookworm.docker packaging
docker run --rm -v "$PWD":/src -w /src sgi-package \
    python3 packaging/sgi-package.py --tag sgi-origami-11.1.50-1
```

macOS, on an Arm or Intel Mac (the archive matches the host) with the Xcode
command line tools, a Python 3, a Rust toolchain from rustup and
`brew install ninja pkgconf autoconf autoconf-archive automake libtool`.
The build enables QEMU's Rust devices and the GPU back end (rustc 1.95 or
newer), which need `bindgen` on `PATH`; the build stops if the GPU back end
was not built:

```sh
cargo install bindgen-cli --version 0.73.2 --locked
python3 packaging/sgi-package.py
```

Windows, in an MSYS2 MINGW64 shell. QEMU cannot build with MSVC, so vcpkg
runs with a MinGW triplet and the MSYS2 compiler on `PATH`. The archive has
QEMU's Rust devices and the GPU back end, which need rustc 1.95 or newer
(MSYS2's `rust` package, or rustup's `x86_64-pc-windows-gnu` toolchain with
`~/.cargo/bin` on `PATH`) and bindgen with clang's libclang; the build stops
if the GPU back end was not built:

```sh
pacman -S --needed git base-devel autoconf-archive mingw-w64-x86_64-toolchain \
    mingw-w64-x86_64-ninja mingw-w64-x86_64-pkgconf mingw-w64-x86_64-python \
    mingw-w64-x86_64-rust mingw-w64-x86_64-rust-bindgen mingw-w64-x86_64-clang
python packaging/sgi-package.py
```

Windows on Arm builds in an MSYS2 CLANGARM64 shell with the same steps and
the `mingw-w64-clang-aarch64-*` packages. vcpkg takes Clang from `PATH` through
`triplets/arm64-mingw-origami-toolchain.cmake`, and it runs its own x86-64
MSYS2 under emulation, so a build with a cold vcpkg cache takes hours; the
workflow saves the cache even when the build fails.

Android, in the same image with Android NDK r28c (Linux x86-64) and a work
directory outside the source tree mounted. `android-build.py` fetches vcpkg at
`vcpkg-commit`, builds GLib and pixman with vcpkg's static Android triplet,
and cross-builds `qemu-system-mips64`, `qemu-system-ia64`, `qemu-system-i386`,
`qemu-img` and `qemu-sgi-machine-init` against API 30 with the `android` MIPS
and x86 device sets (no CAN FD controller; the Itanium default set has none),
AAudio output and the assembly coroutine backend, which Bionic's signed
`setjmp` buffers need.
QEMU's Rust devices and the GPU back end are cross-built for the
`aarch64-linux-android` target the image installs
(the SGI machines do not configure without them); the DSP56300 JIT is off,
because its cargo build targets the build machine. The builder needs pinned PyPI wheels and
network access, sets `PYTHONHASHSEED=0` for decoder generation, and refuses
a dirty checkout without `--allow-dirty`:

```sh
docker run --rm -v "$PWD":/src -v /opt/android-ndk-r28c:/ndk:ro \
    -v "$RUNNER_TEMP/android":/work -w /src sgi-package \
    python3 packaging/android-build.py --ndk /ndk --work-dir /work \
    --arch arm64 --revision "$(git rev-parse HEAD)" --output-dir dist
```

`--arch x86_64` builds for an Android emulator. The archive is
`sgi-origami-<version>-android-arm64.tar.gz` with the programs stripped in
`bin/` (the emulators keep the symbol `coroutine_asm_switch`, and the
build fails if one loses it), the NDK's `libc++_shared.so` in `lib/`, the
licences and `android-build-receipt.json`, which records the source, tool and
dependency versions, the hashes of the programs and their imports. The unit
tests the release job builds are cross-compiled and run on a device.

rustc links the emulator and gives it its own library directory, on the
build machine, as a RUNPATH entry. `android-build.py` edits every entry
outside `$ORIGIN` out of the programs and tests with Meson's ELF editor,
then fails the build if a shipped file still has one.

A second asset, `sgi-origami-<version>-android-arm64-tests.tar.gz`, carries
the unstripped emulator as `qemu-system-mips64-unstripped`, the tests
`test-coroutine`, `test-thread-pool`, `test-aio`, `test-aio-multithread` and
`test-block-iothread`, any shared library they import, the licences and its own
`SHA256SUMS`, from the same build; its `README.md` (from
`android-tests-README.md`) says how to run them on a device. The release's
`SHA256SUMS` covers it like the archives.

The archive lands in `build-package/dist`. The script stops when an
executable needs a shared library that is neither in `bin/` nor one the host
provides. On Windows it copies the MinGW runtime DLLs the executables need
into `bin/` first. On Linux the host provides X11, ALSA, PulseAudio and udev libraries, which
QEMU links directly (SDL loads only Wayland at run time), so even a headless
host needs `libx11-6`, `libasound2`, `libpulse0` and `libudev1`.

## Tests

`python3 packaging/test_sgi_package.py` covers naming, the library check
and archive layout without building anything, and
`python3 packaging/test_android_build.py` does the same for the Android
builder. `python3 packaging/check-archive-licences.py ARCHIVE...` compares each
archive's `licenses/` with `licence-manifest.json`, which lists every text
each platform ships (`{v}` stands for a version). A missing, unlisted, empty
or unfilled text fails, as does a shipped runtime DLL, `lib/libc++_shared.so`
or Android port without its text. Add a new library's text to the manifest
with the library. The release workflow runs the check on all eight archives
before it publishes. `scripts/ci/sgi-check` runs the three tests with the
other script tests.
