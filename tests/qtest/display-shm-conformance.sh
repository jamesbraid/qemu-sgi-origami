#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# display-shm-conformance.sh QEMU CONFORMANCE QEMU_ARGS...: run the display
# protocol's conformance suite (the application's display-conformance, from the
# origami-display subproject) against a display-shm device started with x-test.
# The suite times guest clock events, so the machine runs; rows that need a
# feature the device does not offer are skipped and listed.
set -u
qemu=$1 suite=$2
shift 2
dir=$(mktemp -d)
trap 'kill "$pid" 2>/dev/null; rm -rf "$dir"' EXIT
sock=$dir/d.sock
"$qemu" "$@" -nodefaults -display none -accel tcg \
    -device display-shm,path="$sock",x-test=on,heads=16 &
pid=$!
i=0
while [ ! -S "$sock" ]; do
    i=$((i + 1))
    if [ $i -gt 600 ] || ! kill -0 "$pid" 2>/dev/null; then
        echo "display-shm-conformance: QEMU did not listen on $sock" >&2
        exit 1
    fi
    sleep 0.2
done
# Not a pipe into tee: the shell would report tee's status, not the suite's.
"$suite" --socket "$sock" --allow-skips >"$dir/out" 2>&1
status=$?
cat "$dir/out"
echo "skipped: $(grep -c '^SKIP' "$dir/out")"
exit $status
