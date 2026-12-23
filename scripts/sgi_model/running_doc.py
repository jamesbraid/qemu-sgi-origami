# SPDX-License-Identifier: BSD-3-Clause

"""Render and check the "how to run it" pages of the SGI manual.

The running pages (docs/system/mips/sgi/running*.rst) say how to start a
machine. Two kinds of content keep them honest, and the rest is prose
that nothing checks.

Generated when the manual is built, by the ``sgi-run`` directive in
docs/sphinx/sgirun.py: the table of selections, the inputs and devices
table, the graphics heads table, and the commands that create a machine's
stores and start it on them. They come from what QEMU says about each
machine's default configuration, kept in running-configurations.json
beside the pages:

    python3 scripts/sgi_model/running_doc.py qemu-system-mips64

Checked by tests:

- ``static_problems`` parses every ``qemu-system-mips64`` and
  ``qemu-sgi-machine-init`` command written in a page and checks its
  machine, node count, processor, ``-cpu``, ``-smp`` and ``-m``. It needs
  no build.
- tests/functional/mips64/test_sgi_manual_commands.py starts every such
  command, and every command this module generates, on a built emulator
  with placeholder files (``start_argv``), checks the refusals the pages
  state and that running-configurations.json is current.
- ``test_references`` checks that each ``:test:`` role names a functional
  test in the mips64 meson.build lists.

Everything else on a page, the descriptions of what a PROM or guest does
and the wording of the table of guests a functional test boots, is
written by hand and no test reads it. Neither check boots a guest.
"""

from __future__ import annotations

import json
import pathlib
import re
import shlex
import subprocess
import sys
import textwrap

try:
    from . import catalogue
except ImportError:         # run as a script
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
    from sgi_model import catalogue

ROOT = pathlib.Path(__file__).resolve().parents[2]
PAGES = ROOT / "docs/system/mips/sgi"
CONFIGURATIONS = PAGES / "running-configurations.json"

# The machine types each running page covers; ``coverage_problems`` finds one
# that none does. ``MACHINE:PROCESSOR`` is the board that takes the processor.
FAMILIES = {
    "running-ip30": ("octane", "octane2"),
    "running-ip32": ("o2", "o2plus"),
    "running-ip20": ("indigo:r4000-100-1m",),
    "running-ip12": ("indigo:r3000a-33-0m",),
    "running-ip27": ("origin200", "origin2000-deskside", "origin2000-rack",
                     "onyx2-deskside", "onyx2-rack"),
    "running-ip35": ("origin300", "fuel", "origin3200", "origin3400",
                     "origin3800", "origin3900", "onyx3000", "onyx3400"),
    "running-ip53": ("origin350", "onyx350", "tezro", "tezro-rack",
                     "onyx4", "onyx4-g2"),
}

# The file names the pages use for inputs the reader supplies, and the
# size of the placeholder the check substitutes for each. A name not
# listed here is refused in a page's command, so a page cannot name a
# file the check does not know how to stand in for.
PLACEHOLDERS = {
    "ip27prom.img": 1 << 20,
    "io6prom.img": 1 << 20,
    "ip30prom.bin": 1 << 20,
    "ip32prom.bin": 512 << 10,
    "ip20prom.bin": 512 << 10,
    "ip12prom.bin": 256 << 10,
    "ip35prom.img": 1476264,
    "disk.img": 1 << 20,
}

# The programs a page's code block may run and the check understands.
PROGRAMS = ("qemu-system-mips64", "qemu-sgi-machine-init")

KIND_NAMES = {
    "ip27-prom": "the IP27 PROM image",
    "io6-prom": "the I/O PROM image",
    "ip30-prom": "the IP30 PROM image",
    "ip32-prom": "the IP32 PROM image",
    "ip35-prom": "the IP35 PROM image",
}
KIND_FILES = {
    "ip27-prom": "ip27prom.img",
    "io6-prom": "io6prom.img",
    "ip30-prom": "ip30prom.bin",
    "ip32-prom": "ip32prom.bin",
    "ip35-prom": "ip35prom.img",
}
# The PROMs a machine runs from a store qemu-sgi-machine-init creates.
STORED_PROMS = ("ip27-prom", "io6-prom", "ip30-prom", "ip35-prom")
INPUT_OPTIONS = {"boot-prom": "--boot-prom", "io-prom": "--io-prom"}

CONSOLE_KINDS = {
    "console": "console",
    "second-port": "second serial port",
    "tablet": "second serial port",
    "system-controller": "system controller console",
    "bring-up": "manufacturing UART",
}


def load(tree: pathlib.Path = ROOT) -> dict:
    """The catalogue, with QEMU's own answers about each machine:
    ``sizes``, by machine type, and ``configurations``, by FAMILIES entry."""
    saved = tree / CONFIGURATIONS.relative_to(ROOT)
    return {**catalogue.load(tree), **json.loads(saved.read_text())}


def capture(qemu: str) -> dict:
    """What @qemu says about the machines the pages cover."""
    specs = [spec for items in FAMILIES.values() for spec in items]
    commands = [("qmp_capabilities", {}), ("query-sgi-machines", {})]
    for spec in specs:
        machine, _, processor = spec.partition(":")
        commands.append(("check-sgi-machine", {
            "machine": machine,
            **({"processor": processor} if processor else {})}))
    commands.append(("quit", {}))
    done = subprocess.run(
        [qemu, "-M", "none", "-nodefaults", "-display", "none",
         "-qmp", "stdio"], check=True, capture_output=True, text=True,
        input="".join(json.dumps({"execute": name, "arguments": arguments})
                      + "\n" for name, arguments in commands))
    # QEMU's member order is a hash table's, so sort them.
    replies = [json.loads(json.dumps(reply["return"], sort_keys=True))
               for reply in map(json.loads, done.stdout.splitlines())
               if "return" in reply]
    return {"sizes": {m["name"]: m["sizes"] for m in replies[1]["machines"]},
            "configurations": {
                spec: reply["configuration"]
                for spec, reply in zip(specs, replies[2:])}}


def sources() -> list[str]:
    """What the generated text depends on, for Sphinx."""
    return [*sorted(str(path) for path in
                    (ROOT / catalogue.CATALOGUE_DIR).rglob("*.json")),
            str(CONFIGURATIONS), catalogue.__file__, __file__]


def machines(cat: dict) -> list[str]:
    """The mips64 machine types; the pages run qemu-system-mips64."""
    return [m["name"] for m in cat["machines"] if m["target"] == "mips64"]


def machine_entry(cat: dict, machine: str) -> dict:
    return next(m for m in cat["machines"] if m["name"] == machine)


def processors(cat: dict, spec: str) -> list[dict]:
    """The processor modules @spec takes: its standard node boards', then
    those of any other brick it can be made of."""
    machine, _, wanted = spec.partition(":")
    entry = machine_entry(cat, machine)
    found = {p["id"]: p for p in entry["processors"]}
    for module in entry.get("modules", ()):
        for p in cat["modules"][module]["type"]["processors"]:
            found.setdefault(p["id"], p)
    return [p for p in found.values() if wanted in ("", p["id"])]


def property_of(options: str, prop: str) -> str | None:
    for p in options.split(",")[1:]:
        if p.startswith(prop + "="):
            return p.split("=", 1)[1]
    return None


def ranges(values: list[int]) -> str:
    """1, 2, 3, 5 as "1-3, 5"."""
    out: list[str] = []
    values = sorted(values)
    i = 0
    while i < len(values):
        j = i
        while j + 1 < len(values) and values[j + 1] == values[j] + 1:
            j += 1
        out.append(str(values[i]) if i == j else f"{values[i]}-{values[j]}")
        i = j + 1
    return ", ".join(out)


def size_text(n: int) -> str:
    for unit, shift in (("MiB", 20), ("KiB", 10)):
        if n >= 1 << shift and n % (1 << shift) == 0:
            return f"{n >> shift} {unit}"
    return f"{n} bytes"


# ---- rendering -----------------------------------------------------------

def table(header: list[str], rows: list[list[str]], widths=None) -> str:
    out = [".. list-table::", "   :header-rows: 1"]
    if widths:
        out.append("   :widths: " + " ".join(str(w) for w in widths))
    out.append("")
    for line in (header, *rows):
        for i, cell in enumerate(line):
            out.append(("   * - " if i == 0 else "     - ") + cell)
    out.append("")
    return "\n".join(out)


def literal(text: str) -> str:
    return f"``{text}``"


def processor_text(processor: dict) -> str:
    return f"{processor['cpu-type']} {processor['clock-hz'] // 1000000} MHz"


def machines_table(cat: dict, spec: str) -> str:
    """The machine type's standard sizes and the processor modules its
    standard node boards take, each as the option value that picks it."""
    entry = machine_entry(cat, spec.partition(":")[0])
    pick = len(entry["processors"]) > 1
    found = [p for p in processors(cat, spec) if p in entry["processors"]]
    cpus = [(f"{literal(p['id'])}, " if pick else "") + processor_text(p)
            + (" (default)" if pick and p["default"] else "") for p in found]
    memory = sorted({m for p in found for m in p["memory"]["accepted-mib"]})
    default = found[0]["memory"]["default-mib"]
    sizes: dict[int, list[int]] = {}
    for size in cat["sizes"][entry["name"]]:
        sizes.setdefault(size["smp"], []).append(size["nodes"])
    return table(
        ["``-M``", "Processor module", "``-smp`` (node boards)",
         "Memory per node board, MiB"],
        [[literal(entry["name"]),
          "\n       ".join("- " + c for c in cpus) if pick else cpus[0],
          ", ".join(f"{smp} ({' or '.join(map(str, nodes))})"
                    for smp, nodes in sizes.items()),
          f"{memory[0]}" if len(memory) == 1 else
          f"{default} default, {memory[0]} to {memory[-1]}"]],
        [15, 35, 35, 15])


def inputs_table(cat: dict, spec: str) -> str:
    c = cat["configurations"][spec]
    definitions = {d["name"]: d for d in cat["properties"]}
    uses = c["properties"]
    rows = [["Firmware", "; ".join(
        KIND_NAMES.get(f["kind"], f["kind"])
        + (" (required)" if f["required"] else " (optional)")
        for f in c["firmware"])]]
    identity = [literal(u["name"]) for u in uses
                if definitions[u["name"]]["identity"]]
    if identity:
        rows.append(["Identity properties", ", ".join(identity)])
    required = [literal(u["name"]) for u in uses if u["required"]]
    if required:
        rows.append(["Required properties", ", ".join(required)])
    if c["stores"]:
        rows.append(["Writable stores", ", ".join(
            f"{literal(s['name'])} {size_text(s['size'])}"
            for s in c["stores"])])
    ports = sorted((line for line in c["serial-lines"]
                    if "serial" in line and line["kind"] in CONSOLE_KINDS),
                   key=lambda line: line["serial"])
    rows.append(["Serial ports, in ``-serial`` order", ", ".join(
        f"{line['serial'] + 1}: {CONSOLE_KINDS[line['kind']]}"
        for line in ports)])
    scsi = [f"{literal(a['bus'])} ({a['type']}, targets "
            f"{ranges(a['targets']) or 'none'})" for a in c["scsi-buses"]]
    rows.append(["Disk buses", "; ".join(scsi)])
    nets = [f"{literal(n['nic-model'])}, seen by the guest as "
            f"{literal(n['interface'])}" for n in c["networks"]]
    rows.append(["Onboard network", "; ".join(nets)])
    entry = machine_entry(cat, spec.partition(":")[0])
    return table(["", entry["description"]], rows, [25, 75])


def graphics_table(cat: dict, spec: str) -> str:
    slots = cat["configurations"][spec].get("graphics", {}).get("slots", [])
    if not slots:
        return ""
    default = []
    optional: dict[str, list[str]] = {}
    for s in slots:
        devices = {f["family"]: f["device"] for f in s["families"]}
        if s.get("default"):
            d = s["default"]
            default.append(f"{literal(devices[d['family']])} product "
                           f"{literal(d['product'])} in {literal(s['name'])}")
        for f in s["families"]:
            optional.setdefault(f["device"], []).append(s["name"])
    fits = "; ".join(
        f"{literal(dev)} in " + ", ".join(literal(n) for n in names)
        for dev, names in optional.items())
    return table(["Machine", "Head fitted by default",
                  "Devices a slot takes"],
                 [[literal(spec.partition(":")[0]),
                   "; ".join(default) or "none", fits]], [20, 30, 50])


def launch_commands(cat: dict, spec: str) -> list[str]:
    """The two commands that create a machine's stores and start it on
    them, for its default configuration."""
    c = cat["configurations"][spec]
    options, _, processor = spec.partition(":")
    if processor:
        options += f",processor={processor}"
    firmware = c["firmware"]
    if any(f["kind"] not in STORED_PROMS for f in firmware):
        raise ValueError(f"{spec} is not started on stores that "
                         "qemu-sgi-machine-init creates")
    init = ["qemu-sgi-machine-init", "--machine", options]
    for item in firmware:
        if item["required"]:
            init += [INPUT_OPTIONS[item["name"]], KIND_FILES[item["kind"]]]
    init.append("state")
    binds = ",".join(f"{s['name']}={s['name']}" for s in c["stores"])
    run = ["qemu-system-mips64", "-M", f"{options},{binds}"]
    for s in c["stores"]:
        run += ["-blockdev", f"driver=file,filename=state/{s['name']}.raw,"
                f"node-name={s['name']}"]
    run += ["-display", "none", "-nodefaults", "-monitor", "none",
            "-serial", "stdio"]
    return [shlex.join(init), shlex.join(run)]


NO_VALUE = ("-nodefaults", "-nographic", "-S")


def wrapped(words: list[str], width: int = 70) -> list[str]:
    """Shell lines for a command: an option stays with its value, and a
    line breaks before the next piece once it would pass width."""
    pieces = [[words[0]]]
    i = 1
    while i < len(words):
        w = words[i]
        if w.startswith("-") and w not in NO_VALUE and i + 1 < len(words):
            pieces.append([w, words[i + 1]])
            i += 2
        else:
            pieces.append([w])
            i += 1
    lines, cur = [], ""
    for piece in pieces:
        text = " ".join(shlex.quote(w) for w in piece)
        if cur and len(cur) + 1 + len(text) > width:
            lines.append(cur)
            cur = "    " + text
        else:
            cur = f"{cur} {text}" if cur else text
    lines.append(cur)
    return [ln + " \\" for ln in lines[:-1]] + [lines[-1]]


def launch_block(cat: dict, spec: str) -> str:
    out = [".. code-block:: shell", ""]
    for cmd in launch_commands(cat, spec):
        out += ["   " + ln for ln in wrapped(shlex.split(cmd))] + [""]
    return "\n".join(out)


RENDERERS = {
    "machines": machines_table,
    "inputs": inputs_table,
    "graphics": graphics_table,
    "launch": launch_block,
}


def render(kind: str, spec: str, cat: dict | None = None) -> str:
    cat = cat or load()
    if spec not in cat["configurations"]:
        raise ValueError(f"no running page covers {spec!r}")
    return RENDERERS[kind](cat, spec)


# ---- reading the commands a page contains --------------------------------

def code_blocks(text: str) -> list[str]:
    """The body of each shell code block and literal block in a page."""
    lines = text.split("\n")
    blocks = []
    i = 0
    while i < len(lines):
        line = lines[i]
        starts = re.match(r"\s*\.\. code-block:: (shell|sh)\s*$", line) or \
            (line.rstrip().endswith("::") and
             not re.match(r"\s*\.\. ", line))
        if not starts:
            i += 1
            continue
        indent = len(line) - len(line.lstrip())
        j = i + 1
        body = []
        while j < len(lines) and (not lines[j].strip() or
                                  len(lines[j]) - len(lines[j].lstrip())
                                  > indent):
            body.append(lines[j])
            j += 1
        blocks.append("\n".join(body))
        i = j
    return blocks


def command_blocks(text: str) -> list[list[list[str]]]:
    """The commands of each code block that runs one of PROGRAMS, one list
    of argument vectors per block. A block is one session: its
    qemu-sgi-machine-init commands create what its qemu-system-mips64
    command binds."""
    out = []
    for block in code_blocks(text):
        found = commands_of(block)
        if found:
            out.append(found)
    return out


def commands(text: str) -> list[list[str]]:
    """Every command in the page's code blocks that runs one of PROGRAMS,
    as an argument vector."""
    return [c for block in command_blocks(text) for c in block]


def commands_of(block: str) -> list[list[str]]:
    """The PROGRAMS commands of one code block."""
    # As the shell reads it: the block's own indentation is gone, and a
    # backslash and newline vanish without leaving a space.
    joined = textwrap.dedent(block).replace("\\\n", "")
    found = []
    for line in joined.split("\n"):
        line = line.strip()
        if not line:
            continue
        try:
            words = shlex.split(line)
        except ValueError:
            continue
        if words and words[0] in PROGRAMS:
            found.append(words)
    return found


def option_values(argv: list[str], *names: str) -> list[str]:
    return [argv[i + 1] for i, a in enumerate(argv[:-1]) if a in names]


# ---- checks that need no build -------------------------------------------

def mem_mib(value: str) -> int:
    m = re.fullmatch(r"(\d+)([KMGT]?)", value.upper())
    if not m:
        raise ValueError(value)
    n, unit = int(m.group(1)), m.group(2)
    if unit == "":
        return n
    return n * {"K": 1, "M": 1, "G": 1024, "T": 1 << 20}[unit] // (
        1024 if unit == "K" else 1)


def machine_problems(cat: dict, argv: list[str], where: str) -> list[str]:
    out = []
    selections = option_values(argv, "-M", "-machine")
    if argv[0] == "qemu-sgi-machine-init":
        selections = option_values(argv, "-M", "--machine")
    if not selections:
        return [f"{where}: no -M selection in {shlex.join(argv)}"]
    options = selections[0]
    name = options.split(",")[0]
    if name not in machines(cat):
        return [f"{where}: {name!r} is not a catalogue machine type"]
    chosen = property_of(options, "processor")
    cpus = [cpu.split(",")[0] for cpu in option_values(argv, "-cpu")]
    fitted = [p for p in processors(cat, name)
              if chosen == p["id"] or chosen is None and (
                  # Only an Indigo picks its board by -cpu.
                  p["cpu-type"] in cpus if name == "indigo" and cpus
                  else p["default"])]
    if not fitted:
        return [f"{where}: {options} {' '.join(cpus)} is not a processor of "
                f"{name}"]
    if cpus and fitted[0]["cpu-type"] not in cpus:
        out.append(f"{where}: -cpu {cpus[0]} is not a processor of {options}")
    if ",modules." in options:
        return out
    sizes = cat["sizes"][name]
    nodes = property_of(options, "nodes")
    smp = option_values(argv, "-smp")
    if nodes is not None:
        sizes = [s for s in sizes if str(s["nodes"]) == nodes]
    if smp:
        sizes = [s for s in sizes if str(s["smp"]) == smp[0].split(",")[0]]
    if not sizes:
        return out + [f"{where}: {name} has no standard configuration of "
                      f"{' '.join(smp) or 'any'} processors on "
                      f"{nodes or 'any'} node boards"]
    for mem in option_values(argv, "-m"):
        total, n = mem_mib(mem.split(",")[0]), sizes[0]["nodes"]
        accepted = {a for p in fitted for a in p["memory"]["accepted-mib"]}
        if total % n or total // n not in accepted:
            out.append(f"{where}: -m {mem} gives {total / n:g} MiB per "
                       f"node board, which {options} does not accept")
    return out


FILE_WORD = re.compile(r"[\w.-]+\.(?:img|bin|raw|qcow2)\Z")


def file_problems(argv: list[str], where: str) -> list[str]:
    out = []
    for word in argv:
        for piece in re.split(r"[=,]", word):
            if FILE_WORD.match(piece) and piece not in PLACEHOLDERS \
                    and not word.startswith("filename=state/") \
                    and not piece.startswith("state/"):
                out.append(f"{where}: {piece!r} has no placeholder; use a "
                           "name from PLACEHOLDERS")
    return out


def static_problems(text: str, name: str, cat: dict | None = None) -> list[str]:
    cat = cat or load()
    out = []
    for n, argv in enumerate(commands(text), 1):
        where = f"{name} command {n}"
        out += machine_problems(cat, argv, where)
        out += file_problems(argv, where)
    return out


def coverage_problems(pages: dict[str, str], cat: dict | None = None) -> list[str]:
    """Every machine type has one running page, unless its boards are split
    across pages by ``MACHINE:PROCESSOR``, and each page uses the generated
    tables for each of its machines."""
    cat = cat or load()
    out = []
    covered: dict[str, str] = {}
    for page, items in FAMILIES.items():
        for spec in items:
            machine, _, board = spec.partition(":")
            clash = [k for k in covered if k.partition(":")[0] == machine
                     and (k == spec or not board or ":" not in k)]
            if clash:
                out.append(f"{spec} is listed for {covered[clash[0]]} "
                           f"and {page}")
            covered[spec] = page
            if machine not in machines(cat):
                out.append(f"{page}: {machine} is not a catalogue machine "
                           "type")
                continue
            if not processors(cat, spec):
                out.append(f"{page}: {machine} has no processor {board}")
            used = set(re.findall(
                r"\.\. sgi-run:: (\w+) " + re.escape(spec) + r"\s*$",
                pages.get(page, ""), re.M))
            for kind in ("machines", "inputs"):
                if kind not in used:
                    out.append(f"{page}: no 'sgi-run:: {kind} {spec}'")
    named = {spec.partition(":")[0] for spec in covered}
    out += [f"{machine}'s {p['id']} board has no running page"
            for machine in sorted(named & set(machines(cat)))
            if machine not in covered for p in processors(cat, machine)
            if f"{machine}:{p['id']}" not in covered]
    return out + [f"machine type {machine} has no running page"
                  for machine in machines(cat) if machine not in named]


TEST_REFERENCE = re.compile(r":test:`(\w+)`")
MESON = ROOT / "tests/functional/mips64/meson.build"


def test_lists(meson_text: str | None = None) -> dict[str, list[str]]:
    """The mips64 functional tests by suite, from the meson.build lists
    ``tests_mips64_system_quick`` and ``tests_mips64_system_thorough``.
    Quick tests run in a plain CI run. Thorough tests run in the nightly
    set, and those that boot a guest skip without the SGI asset
    directory."""
    text = meson_text if meson_text is not None else MESON.read_text()
    out = {}
    for suite in ("quick", "thorough"):
        m = re.search(r"^tests_mips64_system_" + suite
                      + r"\s*(\+?=)\s*\[(.*?)\]", text, re.M | re.S)
        body = m.group(2) if m else ""
        body = re.sub(r"#[^\n]*", "", body)
        out[suite] = re.findall(r"'(\w+)'", body)
    # Entries appended after the definition, as `+= ['name']`.
    for suite, name in re.findall(
            r"tests_mips64_system_(quick|thorough)\s*\+=\s*\[\s*'(\w+)'",
            text):
        out[suite].append(name)
    return out


def test_suite(name: str, meson_text: str | None = None) -> str | None:
    for suite, names in test_lists(meson_text).items():
        if name in names:
            return suite
    return None


def test_references(text: str, root: pathlib.Path = ROOT) -> list[str]:
    """Each ``:test:`name``` in a page names a functional test file that
    exists and sits in one of the mips64 meson.build test lists."""
    out = []
    meson = (root / "tests/functional/mips64/meson.build").read_text()
    for name in sorted(set(TEST_REFERENCE.findall(text))):
        if not (root / f"tests/functional/mips64/test_{name}.py").is_file():
            out.append(f"test_{name}.py does not exist")
        if test_suite(name, meson) is None:
            out.append(f"{name} is in neither tests_mips64_system list in "
                       "tests/functional/mips64/meson.build")
    return out


# ---- starting a command for the build-backed check ----------------------

def start_argv(argv: list[str]) -> list[str]:
    """A page's qemu-system-mips64 command made safe to run unattended:
    paused at reset, with a QMP monitor on standard input and output, and
    the serial port and monitor that the page sent to standard input and
    output sent nowhere."""
    out = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "-nographic":
            out += ["-display", "none", "-serial", "null"]
        elif a in ("-serial", "-monitor") and argv[i + 1] == "stdio":
            out += [a, "null"]
            i += 1
        else:
            out.append(a)
        i += 1
    if "-monitor" not in out:
        out += ["-monitor", "none"]
    return out + ["-S", "-qmp", "stdio"]


if __name__ == "__main__":
    CONFIGURATIONS.write_text(
        catalogue.dense(capture(sys.argv[1])) + "\n")
