#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check sgi-crime-iris-known.h against the iris renderer, one case at a time.

A listed case must still fail its own assertion, without QEMU dying; any other
case must pass on an iris machine. Too slow for CI. From the build directory:

    ../tests/qtest/sgi-crime-iris-check.py [-j 4]
"""

import argparse
import concurrent.futures
import os
import pathlib
import re
import subprocess
import sys

TESTS = ("render", "mte", "legacy", "invalid-clear", "error", "ram")


def listed():
    """The known list, as {path: reason macro}."""
    header = pathlib.Path(__file__).with_name("sgi-crime-iris-known.h")
    return dict(re.findall(r'\{ "([^"]+)",\s*(IRIS_\w+) \}',
                           header.read_text()))


def cases(env, name):
    binary = f"tests/qtest/sgi-crime-{name}-test"
    out = subprocess.run([binary, "-l"], env=env, capture_output=True,
                         text=True, check=True).stdout
    return [(binary, path) for path in
            re.findall(r"^(?:# )?(/\S+[^:\s])$", out, re.M)]


def check(env, known, binary, path):
    """Return why the case is not as listed, or None."""
    name = path.split("/", 2)[-1].lstrip("/")
    reason = known.get(name)
    # The RAM test names its engines itself; only its listed cases matter.
    if reason is None and "-ram-test" in binary:
        return None
    run = subprocess.run([binary, "-p", path], env=env, timeout=600,
                         capture_output=True, text=True, errors="replace")
    out = run.stdout + run.stderr
    if "detected QEMU death" in out or "terminated by signal" in out:
        return f"{name}: QEMU died"
    iris = "x-engine=iris" in out
    if reason == "IRIS_NO_MACHINE":
        if run.returncode or iris:
            return f"{name}: listed as starting no iris machine"
    elif reason:
        if run.returncode == 0:
            return f"{name}: listed, but passes"
        if not re.search(r"^(\*\*\n)?ERROR:", out, re.M):
            return f"{name}: listed, but dies without an assertion"
    elif run.returncode:
        return f"{name}: fails and is not listed"
    elif not iris:
        return f"{name}: passes without starting an iris machine"
    elif "iris cannot finish" in out:
        return f"{name}: passes on reads iris had not finished"
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("-j", type=int, default=4, help="cases at once")
    args = parser.parse_args()
    env = dict(os.environ, SGI_CRIME_ENGINE="iris",
               SGI_CRIME_IRIS_RUN_KNOWN="1", G_TEST_DBUS_DAEMON="")
    env.setdefault("QTEST_QEMU_BINARY", "./qemu-system-mips64")
    known = listed()
    every = [case for name in TESTS for case in cases(env, name)]
    names = {path.split("/", 2)[-1].lstrip("/") for _, path in every}
    wrong = [f"{name}: listed, but no such case"
             for name in sorted(set(known) - names)]
    with concurrent.futures.ThreadPoolExecutor(args.j) as pool:
        wrong += filter(None, pool.map(
            lambda case: check(env, known, *case), every))
    print("\n".join(wrong))
    print(f"{len(every)} cases, {len(known)} listed, {len(wrong)} wrong")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
