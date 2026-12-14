#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# build_binary.sh MANIFEST PACKAGE TARGET_DIR OUTPUT: build one cargo package's
# binary of the same name and copy it to OUTPUT only when its bytes changed.
set -e
manifest=$1 package=$2 target=$3 out=$4
cargo build --release --locked -p "$package" --manifest-path "$manifest" \
    --target-dir "$target" >&2
bin=$target/release/$package
cmp -s "$bin" "$out" 2>/dev/null || cp "$bin" "$out"
