#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Reject qtest sources that are absent from the Meson test lists."""

from pathlib import Path
from collections import Counter
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
QTEST = ROOT / "tests" / "qtest"
IA64_KCONFIG = ROOT / "hw" / "ia64" / "Kconfig"
IA64_DEFAULT_MAK = ROOT / "configs" / "devices" / "ia64-softmmu" / "default.mak"
FAMILIES = ("sn0-", "sn1-", "sgi-", "mips64-")
# These device tests kept their upstream-style names when they moved onto
# the SGI Bridge test fixture. New SGI tests use the sgi- family above.
BRIDGE_CARD_TESTS = ("bcm570x-test", "tigon-test", "xframe-test",
                     "usb-lucent-ohci-test")
QOS_CARD_SOURCES = ("qlogic-isp-test.c", "scsi-tape-test.c")
FAMILY_GUARDS = {
    "sn0-": r"CONFIG_SGI_SN0",
    "sn1-": r"CONFIG_SGI_(?:SN1|BEDROCK(?:_[A-Z0-9_]+)?|L1|XBRIDGE)",
    "mips64-": r"CONFIG_MALTA",
}


# Shared symbols a gated machine's sources need. Another machine selecting
# them hides the loss, so a build without that machine would fail instead.
IA64_MACHINE_SELECTS = {"ALTIX330": ("SGI_IA64_STORAGE", "SGI_SN2_NODE")}


def registration_names(meson: str) -> set[str]:
    text = "\n".join(line for line in meson.splitlines()
                     if not line.lstrip().startswith("#"))
    # A timeout entry does not put a binary in a test suite.
    text = re.sub(r"(?ms)^slow_qtests\s*=\s*\{.*?^\}", "", text)
    # Meson also uses quoted strings for suite labels such as 'sgi-qtest'.
    # Registered qtest executables all use the source basename's -test suffix.
    return {name for name in re.findall(r"'([^']+)'", text)
            if name.endswith("-test")}


def guarded_names(meson: str, config_pattern: str) -> set[str]:
    """Names in a test list selected by the expected device guard."""
    meson = "\n".join(line for line in meson.splitlines()
                      if not line.lstrip().startswith("#"))
    blocks = re.finditer(
        rf"(?:{config_pattern})'\s*\)\s*\?\s*\[(.*?)\]", meson, re.S
    )
    return {name for block in blocks
            for name in re.findall(r"'([^']+)'", block.group(1))}


def ia64_gate_problems(meson: str, kconfig: str, default_mak: str) -> list[str]:
    """Fail a gate symbol that is undefined or never enabled: its qtest
    would drop out of the run silently while still looking registered."""
    uncommented = "\n".join(line for line in meson.splitlines()
                            if not line.lstrip().startswith("#"))
    block = re.search(r"(?s)^qtests_ia64\s*=(.*?)(?:\n\s*\n|\Z)",
                      uncommented, re.M)
    if not block:
        return ["qtests_ia64 is not a top-level list"]
    gates = re.findall(r"has_key\('CONFIG_(\w+)'\)", block.group(1))
    if not gates:
        return ["qtests_ia64 has no device gate to check"]
    problems = []
    for symbol in gates:
        body = re.search(rf"(?ms)^config {symbol}\n(.*?)(?=^\S|\Z)", kconfig)
        if not body:
            problems.append(f"CONFIG_{symbol} gates an ia64 qtest but "
                            "hw/ia64/Kconfig does not define it")
            continue
        enabled = (re.search(rf"(?m)^CONFIG_{symbol}=y\s*$", default_mak) or
                   re.search(rf"(?m)^\s+(?:select|imply) {symbol}\b", kconfig))
        if not enabled:
            problems.append(f"CONFIG_{symbol} gates an ia64 qtest but nothing "
                            "enables it")
        problems.extend(f"config {symbol} does not select {need}"
                        for need in IA64_MACHINE_SELECTS.get(symbol, ())
                        if not re.search(rf"(?m)^\s+select {need}$",
                                         body.group(1)))
    return problems


def registration_occurrences(meson: str) -> Counter[str]:
    """Count names in top-level qtest lists, excluding conditional rewrites.

    A conditional rewrite such as the XBridge fixture's indented
    `sn1_xbridge_qtests = [...]` narrows an earlier list. It does not add a
    second registration. A second name in a top-level list does.
    """
    counts: Counter[str] = Counter()
    lines = meson.splitlines()
    collecting = False
    for line in lines:
        if line and not line[0].isspace():
            assignment = re.match(r"([A-Za-z_]\w*)\s*=", line)
            name = assignment.group(1) if assignment else ""
            collecting = (name.startswith("qtests_") or name.endswith("_qtests")) \
                and name != "slow_qtests"
        if collecting and not line.lstrip().startswith("#"):
            counts.update(name for name in re.findall(r"'([^']+)'", line)
                          if name.endswith("-test") and
                          (name.startswith(FAMILIES) or name in BRIDGE_CARD_TESTS))
    return counts


def registered_paths(source: str) -> list[str]:
    """GLib test paths a qtest source registers, without the target prefix.

    qtest_add_func() and its relatives put "/<target>/" in front of the path
    they are given, which may be split over adjacent string literals. A
    grouped test registers through its own add_case() or add_fresh_case(),
    which call them.
    """
    calls = re.finditer(
        r'\b(?:qtest_add(?:_func|_data_func|_data_func_full)?|'
        r'add_(?:fresh_|data_)?case)\(\s*((?:"[^"]*"\s*)+)', source)
    return ["".join(re.findall(r'"([^"]*)"', call.group(1))) for call in calls]


def generated_suites(source: str, cases: list[str]) -> tuple[set[str],
                                                             list[str]]:
    """Suites whose cases a source names at run time, and bad templates.

    A grouped test may build some case paths from a printf template, such
    as "sn0/x/suite/%s", whose case names this check cannot see. Any string
    literal that starts like a literal case's path and holds a conversion is
    taken as such a template, and the text before its last "/" as a suite.
    A conversion before that "/" would hide the suite as well, so it is a
    problem.
    """
    roots = {case.split("/", 1)[0] for case in cases if "/" in case}
    suites, problems = set(), []
    for literal in re.finditer(r'(?:"[^"\n]*"\s*)+', source):
        text = "".join(re.findall(r'"([^"\n]*)"', literal.group(0)))
        if ("%" not in text or "/" not in text or
                not re.fullmatch(r"[\w.%/-]+", text) or
                text.split("/", 1)[0] not in roots):
            continue
        suite = text.rsplit("/", 1)[0]
        if "%" in suite:
            problems.append(f"template {text} hides its suite")
        else:
            suites.add(suite)
    return suites, problems


def group_problems(name: str, groups: str, source: str) -> list[str]:
    """Check that a test's groups take every case it registers, once.

    A groups line is a group name and a GLib path, which names one case or a
    suite whose cases directly under it all join the group. The path keeps
    its target prefix, which the source's registrations do not spell. A
    suite whose cases come from a template (see generated_suites()) can
    only join a group whole, by its own line.
    """
    problems = []
    paths = []
    for number, line in enumerate(groups.splitlines(), 1):
        words = line.split()
        if not words or words[0].startswith("#"):
            continue
        if len(words) != 2 or words[1].count("/") < 2:
            problems.append(f"{name}-groups.txt:{number} is not "
                            "'GROUP /TARGET/PATH'")
            continue
        paths.append(words[1].split("/", 2)[2])
    cases = registered_paths(source)
    generated, bad = generated_suites(source, cases)
    problems.extend(f"{name} {problem}" for problem in bad)
    taken = Counter()
    for case in cases:
        taken[case] = sum(path in (case, case.rsplit("/", 1)[0])
                          for path in paths)
    problems.extend(f"{name} case {case} is in no group"
                    for case in cases if not taken[case])
    problems.extend(f"{name} case {case} is in more than one group"
                    for case in cases if taken[case] > 1)
    for suite in sorted(generated):
        count = paths.count(suite)
        if not count:
            problems.append(f"{name} suite {suite} is in no group")
        elif count > 1:
            problems.append(f"{name} suite {suite} is in more than one "
                            "group")
    suites = {case.rsplit("/", 1)[0] for case in cases} | generated
    problems.extend(f"{name}-groups.txt names {path}, which {name} "
                    "does not register"
                    for path in paths
                    if path not in cases and path not in suites)
    return problems


def main() -> int:
    meson = (QTEST / "meson.build").read_text()
    names = registration_names(meson)
    problems = []
    problems.extend(f"{n} is registered more than once"
                    for n, count in registration_occurrences(meson).items()
                    if count > 1)
    if "qtests_ia64" in meson:
        problems.extend(ia64_gate_problems(
            meson, IA64_KCONFIG.read_text(), IA64_DEFAULT_MAK.read_text()))
    qos_sources = re.search(r"(?s)qos_test_ss\.add\(\s*(.*?)\n\)", meson)
    qos_names = set(re.findall(r"'([^']+)'", qos_sources.group(1))) \
        if qos_sources else set()
    for prefix in FAMILIES:
        sources = {p.stem for p in QTEST.glob(f"{prefix}*-test.c") if p.is_file()}
        # qos-test links these sources in, so they run without a name of their own.
        registered = {n for n in names if n.startswith(prefix)} | \
            {Path(n).stem for n in qos_names if n.startswith(prefix)}
        problems.extend(f"{n}.c is not registered" for n in sources - registered)
        problems.extend(f"{n} has no source" for n in registered - sources)
        if prefix in FAMILY_GUARDS:
            guarded = guarded_names(meson, FAMILY_GUARDS[prefix])
            problems.extend(f"{n} is outside its device guard"
                            for n in (sources & registered) - guarded)
    for name in BRIDGE_CARD_TESTS:
        if (QTEST / f"{name}.c").is_file() and name not in names:
            problems.append(f"{name}.c is not registered")
        if name in names and not (QTEST / f"{name}.c").is_file():
            problems.append(f"{name} has no source")
    for name in QOS_CARD_SOURCES:
        if (QTEST / name).is_file() and name not in qos_names:
            problems.append(f"{name} is not in the qos-test sources")
        if name in qos_names and not (QTEST / name).is_file():
            problems.append(f"{name} has no source")
    for groups in QTEST.glob("*-test-groups.txt"):
        name = groups.name[:-len("-groups.txt")]
        source = QTEST / f"{name}.c"
        if not source.is_file():
            problems.append(f"{groups.name} has no source")
            continue
        problems.extend(group_problems(name, groups.read_text(),
                                       source.read_text()))
    for problem in sorted(problems):
        print(f"FAIL {problem}")
    if problems:
        return 1
    print("qtest sources are registered")
    return 0


if __name__ == "__main__":
    sys.exit(main())
