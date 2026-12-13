#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# display-pin.sh COMMIT: point subprojects/origami-display.wrap at the app
# repository's COMMIT (a full sha, never a tag name) and refresh the lock that
# resolves the crate's dependencies.
set -eu
rev=$1
case $rev in
    *[!0-9a-f]* | "") echo "COMMIT must be a full lowercase sha" >&2; exit 1 ;;
esac
[ ${#rev} -eq 40 ] || { echo "COMMIT must be a full 40-digit sha" >&2; exit 1; }
root=$(cd "$(dirname "$0")/../.." && pwd)
url=$(sed -n 's/^url = //p' "$root/subprojects/origami-display.wrap")
# The tree sgi-gpu's path dependency points at, overlay included, made the way
# Meson makes it: a depth-1 fetch of the commit.
dest=$root/subprojects/origami-display
rm -rf "$dest"
git init -q "$dest"
git -C "$dest" remote add origin "$url"
git -C "$dest" fetch -q --depth 1 origin "$rev"
git -C "$dest" -c advice.detachedHead=false checkout -q FETCH_HEAD
cp -R "$root/subprojects/packagefiles/origami-display/." "$dest/"
# Keeps every locked version; cargo adds and drops only what the manifest changed.
(cd "$root/rust/sgi-gpu" && cargo metadata --format-version 1 >/dev/null)
sed -i "s#^revision = .*#revision = $rev#" "$root/subprojects/origami-display.wrap"
echo "origami-display.wrap now names $rev"
