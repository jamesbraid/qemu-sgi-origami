<!-- SPDX-License-Identifier: BSD-3-Clause -->

# Android device tests and unstripped emulator

Built with the release configuration, API 30 and 16 KiB-aligned load
segments, like the `android-arm64` archive:

- `qemu-system-mips64-unstripped`: the emulator with its symbols and debug
  information, for tracing a crash. The archive ships it stripped.
- `test-coroutine`, `test-thread-pool`, `test-aio`, `test-aio-multithread`,
  `test-block-iothread`: QEMU's unit tests, cross-compiled, never run on the
  build machine.
- `lib/libc++_shared.so`, if any of them imports it.
- `licenses/`, as in the archive.
- `SHA256SUMS`, covering every other file here.

## Run them

Use an arm64 device whose page size is 16 KiB (`adb shell getconf PAGE_SIZE`
prints 16384). Unpack this archive, then:

```sh
sha256sum -c SHA256SUMS
adb push . /data/local/tmp/origami-tests
adb shell 'cd /data/local/tmp/origami-tests && chmod +x test-* qemu-system-mips64-unstripped'
adb shell 'cd /data/local/tmp/origami-tests && LD_LIBRARY_PATH=$PWD/lib ./test-coroutine'
```

Repeat the last command for each test; a test exits with status 0 when its
cases pass. `/data/local/tmp` is where the shell user may
execute files; run the tests from there and not from shared storage.
