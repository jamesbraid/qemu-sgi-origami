#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# engines-pin.sh COMMIT: point subprojects/sgi-engines.wrap at the iris fork's
# COMMIT (a full sha, never a tag name) and refresh the locks that resolve it.
set -eu
rev=$1
case $rev in
    *[!0-9a-f]* | "") echo "COMMIT must be a full lowercase sha" >&2; exit 1 ;;
esac
[ ${#rev} -eq 40 ] || { echo "COMMIT must be a full 40-digit sha" >&2; exit 1; }
root=$(cd "$(dirname "$0")/../.." && pwd)
url=$(sed -n 's/^url = //p' "$root/subprojects/sgi-engines.wrap")
# The tree the consumers' path dependencies point at, overlay included, made
# the way Meson makes it: a depth-1 fetch of the commit.
dest=$root/subprojects/sgi-engines
rm -rf "$dest"
git init -q "$dest"
git -C "$dest" remote add origin "$url"
git -C "$dest" fetch -q --depth 1 origin "$rev"
git -C "$dest" -c advice.detachedHead=false checkout -q FETCH_HEAD
cp -R "$root/subprojects/packagefiles/sgi-engines/." "$dest/"
# Keeps every locked version; cargo adds and drops only what the manifests changed.
(cd "$dest" && cargo metadata --format-version 1 >/dev/null)
cp "$dest/Cargo.lock" "$root/subprojects/packagefiles/sgi-engines/Cargo.lock"
# Every standalone workspace, so a new dependent cannot be left out of a list.
for lock in $(find "$root/rust" -name Cargo.lock | sort); do
    (cd "$(dirname "$lock")" && cargo metadata --format-version 1 >/dev/null)
done
sed -i "s#^revision = .*#revision = $rev#" "$root/subprojects/sgi-engines.wrap"
echo "sgi-engines.wrap now names $rev"
