# SPDX-License-Identifier: BSD-3-Clause

"""Render and check the "how to run it" pages of the SGI manual.

The running pages (docs/system/mips/sgi/running*.rst) say how to start a
machine. Two kinds of content keep them honest, and the rest is prose
that nothing checks.

Generated when the manual is built, by the ``sgi-run`` directive in
docs/sphinx/sgirun.py, from hw/mips/sgi/catalogue:

- the table of selections, the inputs and devices table, the graphics
  heads table, the short list of facts (accepted ``-cpu`` parts, memory,
  default topology) and the commands that create a machine's stores and
  start it on them.

Checked by tests:

- ``static_problems`` parses every ``qemu-system-mips64`` and
  ``qemu-sgi-machine-init`` command written in a page and checks its
  machine, topology, node count, board, processor, ``-cpu``, ``-smp``,
  ``-m`` and store names against the catalogue. It needs no build.
- tests/functional/mips64/test_sgi_manual_commands.py starts every such
  command, and every command this module generates, on a built emulator
  with placeholder files (``start_argv``), and checks the refusals the
  pages state.
- ``test_references`` checks that each ``:test:`` role names a functional
  test in the mips64 meson.build lists.

Everything else on a page, the descriptions of what a PROM or guest does
and the wording of the table of guests a functional test boots, is
written by hand. A change to the catalogue does not change it and no test
reads it. Neither check boots a guest.
"""

from __future__ import annotations

import pathlib
import re
import shlex
import sys
import textwrap

try:
    from . import catalogue
except ImportError:         # run as a script
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
    from sgi_model import catalogue

ROOT = pathlib.Path(__file__).resolve().parents[2]
CATALOGUE = ROOT / catalogue.CATALOGUE_DIR
PAGES = ROOT / "docs/system/mips/sgi"

# Each running page and the machine types it covers. A machine type that no
# page lists fails ``coverage_problems``. An entry ``MACHINE:TOPOLOGY``
# covers one board of a machine type that two pages share.
FAMILIES = {
    "running-ip30": ("octane", "octane2"),
    "running-ip32": ("o2", "o2plus"),
    "running-ip20": ("indigo:indigo-ip20",),
    "running-ip12": ("indigo:indigo-ip12",),
    "running-ip27": ("origin200", "origin2000", "onyx2"),
    "running-ip35": ("origin300", "fuel", "origin3000"),
    "running-ip53": ("origin350", "onyx350", "tezro", "onyx4"),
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
    return catalogue.load(tree)


def sources() -> list[str]:
    """What the generated text depends on, for Sphinx."""
    return [*sorted(str(path) for path in CATALOGUE.glob("*.json")),
            catalogue.__file__, __file__]


def configurations(cat: dict, machine: str) -> list[dict]:
    """Each selection @machine takes; ``scoped`` may leave one topology."""
    found = [m for m in catalogue.machines(cat) if m["name"] == machine]
    return [c for c in catalogue.configurations(found)
            if cat.get("board") in (None, c["topology"]["name"])]


def machines(cat: dict) -> list[str]:
    """The mips64 machine types; the pages run qemu-system-mips64."""
    return [m["name"] for m in cat["machines"] if m["target"] == "mips64"]


def default_topology(cat: dict, machine: str) -> str | None:
    return next(m.get("default-topology") for m in cat["machines"]
                if m["name"] == machine)


def topologies(cat: dict, machine: str) -> list[str]:
    return next(m["topologies"] for m in cat["machines"]
                if m["name"] == machine)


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


def default_configuration(cat: dict, machine: str) -> dict:
    """What a reader gets by naming the machine type and nothing else: its
    default topology at its most nodes, or its first topology where it has
    no default, with the default processor."""
    found = [c for c in configurations(cat, machine)
             if c["processor"]["default"]]
    default = default_topology(cat, machine)
    named = [c for c in found if c["topology"]["name"] == default]
    return max(named, key=lambda c: c["nodes"]) if named else found[0]


def selection(c: dict) -> str:
    """The -M value of @c, less the choices its processor count settles."""
    return (f"{c['machine']},topology={c['topology']['name']},"
            f"nodes={c['nodes']}")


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


def machines_table(cat: dict, machine: str) -> str:
    """One row per topology and node count of the machine type. The
    processor modules it takes are listed in the row, each as the
    ``processor=`` value that picks it."""
    groups: dict[str, list[dict]] = {}
    for c in configurations(cat, machine):
        groups.setdefault(selection(c), []).append(c)
    rows = []
    for chosen, found in groups.items():
        processors = {c["processor"]["id"]: c["processor"] for c in found}
        default = next(p for p in processors.values() if p["default"])
        pick = len(processors) > 1
        cpus = [(f"{literal(i)}, " if pick else "") + processor_text(p)
                + (" (default)" if pick and p["default"] else "")
                for i, p in processors.items()]
        mem = sorted({m for p in processors.values()
                      for m in p["memory"]["accepted-mib"]})
        span = (f"{mem[0]}" if len(mem) == 1
                else f"{default['memory']['default-mib']} default, "
                f"{mem[0]} to {mem[-1]}")
        rows.append([
            literal(chosen),
            found[0]["topology"]["description"],
            "\n       ".join("- " + c for c in cpus)
            if len(cpus) > 1 else cpus[0],
            ", ".join(str(n) for n in sorted({c["smp"] for c in found})),
            span,
        ])
    return table(["``-M``", "Machine", "Processor module",
                  "``-smp``", "Memory per node, MiB"], rows,
                 [30, 18, 28, 8, 16])


def inputs_table(cat: dict, machine: str) -> str:
    c = default_configuration(cat, machine)
    topology = c["topology"]
    definitions = {d["name"]: d for d in cat["properties"]}
    uses = topology["properties"] + c["processor"].get("properties", [])
    rows = [["Firmware", "; ".join(
        KIND_NAMES.get(f["kind"], f["kind"])
        + (" (required)" if f["required"] else " (optional)")
        for f in topology["firmware"])]]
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
    return table(["", topology["description"]], rows, [25, 75])


def graphics_table(cat: dict, machine: str) -> str:
    rows = []
    for name in topologies(cat, machine):
        g = cat["topologies"][name]["describe"].get("graphics") or {}
        slots = g.get("slots") or []
        if not slots:
            continue
        default = []
        optional: dict[str, list[str]] = {}
        for s in slots:
            devices = {f["family"]: f["device"] for f in s["families"]}
            if s.get("default"):
                d = s["default"]
                default.append(f"{literal(devices[d['family']])} "
                               f"product {literal(d['product'])} in "
                               f"{literal(s['name'])}")
            for f in s["families"]:
                optional.setdefault(f["device"], []).append(s["name"])
        fits = "; ".join(
            f"{literal(dev)} in " + ", ".join(literal(n) for n in names)
            for dev, names in optional.items())
        rows.append([
            literal(name),
            "; ".join(default) or "none",
            fits,
        ])
    if not rows:
        return ""
    return table(["Topology", "Head fitted by default",
                  "Devices a slot takes"], rows, [20, 30, 50])


def facts_list(cat: dict, machine: str) -> str:
    """The catalogue facts a page would otherwise state by hand."""
    found = configurations(cat, machine)
    default = default_topology(cat, machine)
    parts = sorted({c["processor"]["cpu-type"] for c in found})
    mem = sorted({m for c in found
                  for m in c["processor"]["memory"]["accepted-mib"]})
    bullets = ["``-cpu`` names " + (parts[0] if len(parts) == 1 else
                                    "one of " + ", ".join(parts)) + "."]
    if len(mem) == 1:
        bullets.append(f"Memory is exactly {mem[0]} MiB per node.")
    else:
        bullets.append(f"Memory is {mem[0]} to {mem[-1]} MiB per node.")
    if "board" in cat:
        # The page covers one board of a machine type that -cpu selects.
        bullets.append(f"``-cpu {parts[0]}`` builds " + literal(cat["board"])
                       + (" and is the default." if cat["board"] == default
                          else "."))
    elif default:
        bullets.append("Without ``topology=`` the machine builds "
                       + literal(default) + ".")
    else:
        bullets.append("The machine has no default topology: it refuses a "
                       "launch without ``topology=``.")
    return "\n".join(f"- {b}" for b in bullets) + "\n"


def launch_commands(cat: dict, machine: str) -> list[str]:
    """The two commands that create a machine's stores and start it on
    them, for its default selection."""
    c = default_configuration(cat, machine)
    firmware = c["topology"]["firmware"]
    if any(f["kind"] not in STORED_PROMS for f in firmware):
        raise ValueError(f"{machine} is not started on stores that "
                         "qemu-sgi-machine-init creates")
    options = selection(c)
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


def launch_block(cat: dict, machine: str) -> str:
    out = [".. code-block:: shell", ""]
    for cmd in launch_commands(cat, machine):
        out += ["   " + ln for ln in wrapped(shlex.split(cmd))] + [""]
    return "\n".join(out)


RENDERERS = {
    "machines": machines_table,
    "inputs": inputs_table,
    "graphics": graphics_table,
    "facts": facts_list,
    "launch": launch_block,
}


def scoped(cat: dict, spec: str) -> tuple[dict, str]:
    """The catalogue narrowed to what @spec names, and its machine type: a
    machine type, or ``MACHINE:TOPOLOGY`` for the one board a page covers."""
    machine, _, topology = spec.partition(":")
    if machine not in machines(cat):
        raise ValueError(f"the catalogue has no machine type {machine!r}")
    if not topology:
        return cat, machine
    if topology not in topologies(cat, machine):
        raise ValueError(f"{machine!r} has no topology {topology!r}")
    return {**cat, "board": topology}, machine


def render(kind: str, spec: str, cat: dict | None = None) -> str:
    cat, machine = scoped(cat or load(), spec)
    return RENDERERS[kind](cat, machine)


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

def _selected(cat: dict, options: str, cpu: str | None = None) -> list[dict]:
    """The configurations a -M value could mean. A property the value leaves
    out takes the machine's default: the default topology, the most nodes
    the topology accepts and its default processor. A @cpu that the default
    topology lacks picks the one topology that has it."""
    machine = options.split(",")[0]
    found = configurations(cat, machine)
    topology = property_of(options, "topology")
    default = default_topology(cat, machine)
    if (topology is None and cpu and default and not any(
            c["topology"]["name"] == default
            and c["processor"]["cpu-type"] == cpu for c in found)):
        boards = {c["topology"]["name"] for c in found
                  if c["processor"]["cpu-type"] == cpu}
        topology = boards.pop() if len(boards) == 1 else None
    topology = topology or default
    if topology:
        found = [c for c in found if c["topology"]["name"] == topology]
    nodes = property_of(options, "nodes")
    if nodes is not None:
        found = [c for c in found if str(c["nodes"]) == nodes]
    elif found:
        most = max(c["nodes"] for c in found)
        found = [c for c in found if c["nodes"] == most]
    population = property_of(options, "population")
    if population is not None:
        found = [c for c in found
                 if ":".join(map(str, c["population"])) == population]
    processor = property_of(options, "processor")
    return [c for c in found
            if (c["processor"]["default"] if processor is None
                else c["processor"]["id"] == processor)]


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
    known = {
        "topology": set(topologies(cat, name)),
        "nodes": {str(c["nodes"]) for c in configurations(cat, name)},
        "processor": {c["processor"]["id"] for c in configurations(cat, name)},
    }
    for prop, values in known.items():
        value = property_of(options, prop)
        if value is not None and value not in values:
            out.append(f"{where}: {prop}={value} is not offered for {name}")
    cpus = option_values(argv, "-cpu")
    found = _selected(cat, options, cpus[0].split(",")[0] if cpus else None)
    if not found:
        return out + [f"{where}: {options} matches no configuration"]
    parts = {c["processor"]["cpu-type"] for c in configurations(cat, name)}
    for cpu in cpus:
        if cpu.split(",")[0] not in parts:
            out.append(f"{where}: -cpu {cpu} is not a processor of {name}")
    for smp in option_values(argv, "-smp"):
        count = smp.split(",")[0]
        if count.isdigit() and int(count) not in {c["smp"] for c in found}:
            out.append(f"{where}: -smp {count} is not offered for {options}")
    stores = {s["name"] for c in found for s in c["stores"]}
    for prop in options.split(",")[1:]:
        key = prop.split("=")[0]
        if re.fullmatch(r"(node|io)\d+-flash|nvram\d+(-clock)?|module\d+-nvram",
                        key) and key not in stores:
            out.append(f"{where}: {key} is not a store of {options}")
    for mem in option_values(argv, "-m"):
        nodes = {c["nodes"] for c in found}
        if len(nodes) == 1:
            n = nodes.pop()
            total = mem_mib(mem.split(",")[0])
            accepted = {a for c in found
                        for a in c["processor"]["memory"]["accepted-mib"]}
            if total % n or total // n not in accepted:
                out.append(f"{where}: -m {mem} gives {total / n:g} MiB per "
                           f"node, which {options} does not accept")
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
    """Every machine type has a running page, each page uses the
    generated tables for each of its machines, and none is claimed
    twice, except that a machine type's boards may be split across pages by
    ``MACHINE:TOPOLOGY``, which together must cover every board."""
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
            if board and board not in topologies(cat, machine):
                out.append(f"{page}: {machine} has no topology {board}")
            used = set(re.findall(
                r"\.\. sgi-run:: (\w+) " + re.escape(spec) + r"\s*$",
                pages.get(page, ""), re.M))
            for kind in ("machines", "inputs"):
                if kind not in used:
                    out.append(f"{page}: no 'sgi-run:: {kind} {spec}'")
    for machine in machines(cat):
        specs = [k for k in covered if k.partition(":")[0] == machine]
        if not specs:
            out.append(f"machine type {machine} has no running page")
        elif all(":" in k for k in specs):
            missing = set(topologies(cat, machine)) - {
                k.partition(":")[2] for k in specs}
            if missing:
                out.append(f"{machine} boards {sorted(missing)} have no "
                           "running page")
    return out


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
    print(render(*sys.argv[1:3]))
