# SPDX-License-Identifier: BSD-3-Clause

"""The properties a machine takes beyond its topology and parts.

PROPERTY_DEFINITIONS says once what each property is: its kind, the QEMU
option that sets it, the part of the machine it describes and the limits
on its value. `topology_properties` and `processor_properties` say which
of them one topology takes, under which slot keys, and what QEMU does
when they are absent.
"""

from __future__ import annotations

# Keep equal to SGI_POLL_SLEEP_DEFAULT_ON_CPUS in
# include/hw/mips/sgi/sn-poll-sleep.h.
POLL_SLEEP_DEFAULT_ON_CPUS = 128

_TEXT = r"[!-+--~]+"          # printable, no space or comma
_L1_REVISION = r"[0-9]+\.[0-9]+\.[0-9]+"


def _definition(name: str, kind: str, target_kind: str, property_name: str,
                form: str | None, description: str, *,
                device: str | None = None,
                identity: bool = False, allow_empty: bool = False,
                role: str | None = None, **limits) -> dict:
    # A serial-lines target has no property or form: the boolean turns on
    # the serial lines that name it, and each carries its own property.
    target = {"kind": target_kind}
    if property_name is not None:
        target["property"] = property_name
        target["form"] = form
    if device is not None:
        target["device"] = device
    return {"name": name, "kind": kind, "target": target,
            "allow-empty": allow_empty, "identity": identity,
            "description": description,
            **({"role": role} if role else {}), **limits}


PROPERTY_DEFINITIONS: list[dict] = [
    _definition("chassis-eeprom", "file", "machine", "chassis-eeprom", "list",
                "A captured chassis record for one board's one-wire part.",
                identity=True,
                role="part-record"),
    _definition("board-eeprom", "file", "machine", "board-eeprom", "list",
                "A captured board record for one board's one-wire part.",
                identity=True,
                role="part-record"),
    _definition("spd-eeprom", "file", "machine", "spd-eeprom", "list",
                "A captured SPD record for one DIMM; an empty value means "
                "no record.", allow_empty=True,
                role="part-record"),
    _definition("fuel-mac-eeprom", "file", "machine", "fuel-mac-eeprom",
                "plain", "The Fuel L1's station address image.",
                identity=True, size=512,
                role="address"),
    _definition("controller-board-eeprom", "file", "machine",
                "controller-board-eeprom", "keyed-list",
                "A captured board record for one component of an "
                "expansion controller, keyed CONTROLLER/COMPONENT.",
                identity=True,
                role="part-record"),
    _definition("controller-brick-serial", "text", "machine",
                "controller-brick-serial", "keyed-list",
                "The brick serial one expansion controller reports; it "
                "beats brick-serial for that controller.",
                identity=True, role="serial",
                **{"min-length": 1, "max-length": 32,
                                  "pattern": _TEXT}),
    _definition("brick-serial", "text", "global", "brick-serial", "plain",
                "The brick serial every system controller reports.",
                device="sgi-l1", identity=True,
                role="serial",
                **{"min-length": 1, "max-length": 32, "pattern": _TEXT}),
    _definition("debug-switches", "integer", "global", "debug-switches",
                "plain", "The L1's debug switch word.", device="sgi-l1",
                minimum=0, maximum=65535),
    _definition("origin300-l1cmd-compat", "boolean", "machine",
                "origin300-l1cmd-compat", "plain",
                "Accept the L1 commands the model marks synthetic."),
    _definition("board-id-word", "integer", "machine", "board-id-word",
                "plain", "The Bedrock board identity response.",
                minimum=0, maximum=(1 << 64) - 1,
                role="board-id"),
    _definition("bedrock-revision", "integer", "machine", "bedrock-revision",
                "plain", "The Bedrock revision.", minimum=0, maximum=255,
                role="revision"),
    _definition("l1-type-code", "integer", "machine", "l1-type-code",
                "plain", "The L1's reported type character.",
                minimum=0, maximum=255),
    _definition("l1-revision", "text", "machine", "l1-revision", "plain",
                "The L1's reported firmware revision, MAJOR.MINOR.PATCH.",
                role="revision",
                **{"min-length": 5, "max-length": 32,
                   "pattern": _L1_REVISION}),
    _definition("ioc3-subsystem-id", "integer", "machine",
                "ioc3-subsystem-id", "plain",
                "The IOC3 PCI subsystem id.", minimum=0, maximum=65535),
    _definition("flash-select", "boolean", "machine", "flash-select",
                "plain", "The Octane board's flash select input."),
    _definition("flash-strap", "boolean", "machine", "flash-strap",
                "plain", "The Octane board's flash strap input."),
    _definition("io9-ethernet-first", "boolean", "machine",
                "io9-ethernet-first", "plain",
                "Put the IO9's Ethernet at device 3 and its SCSI at 4 on the "
                "Altix 3300's IX-brick; the default is the reverse."),
    _definition("prid", "integer", "cpu", "prid", "plain",
                "The processor revision register of the fitted part "
                "(its own -cpu property: r10000-prid, r12000-prid, "
                "r14000-prid or r16000-prid).",
                minimum=0, maximum=(1 << 32) - 1,
                role="revision"),
    _definition("fpu-id", "integer", "cpu", "fpu-id", "plain",
                "The FPU revision register of the fitted part (the "
                "-cpu property r12000-fpu-id).",
                minimum=0, maximum=(1 << 32) - 1,
                role="revision"),
    _definition("big-endian", "boolean", "global", "big-endian", "plain",
                "The CPU's byte order: on is the shipped O2. Off stands in "
                "for a mode PROM reprogrammed little-endian, an "
                "approximation (the CPU's own big-endian property).",
                device="mips64-cpu"),
    _definition("password-clear-input", "enum", "machine",
                "password-clear-input", "plain",
                "The O2 board's password clear input, whose fitted value "
                "is unknown.", values=["0", "1"]),
    _definition("rom-at29c040a-protection", "enum", "machine",
                "rom-at29c040a-protection", "plain",
                "The O2 ROM part's software data protection at power-up, "
                "whose value is unknown.", values=["disabled", "enabled"]),
    _definition("rom-at29c040a-lower-lock", "enum", "machine",
                "rom-at29c040a-lower-lock", "plain",
                "The O2 ROM part's lower boot block lock at power-up, "
                "whose state is unknown.", values=["unlocked", "locked"]),
    _definition("rom-at29c040a-upper-lock", "enum", "machine",
                "rom-at29c040a-upper-lock", "plain",
                "The O2 ROM part's upper boot block lock at power-up, "
                "whose state is unknown.", values=["unlocked", "locked"]),
    _definition("identity-eprom-file", "file", "machine",
                "identity-eprom-file", "plain",
                "A captured O2 identity chip image.", identity=True,
                size=128,
                role="part-record"),
    _definition("dip-switches", "integer", "machine", "elsc-dip-switches",
                "plain", "The system controller's DIP switch word, as "
                "asserted bits.", minimum=0, maximum=255),
    _definition("l2-controller", "boolean", "serial-lines", None, None,
                "Bind the C-brick L1s' L2 links to chardevs for a companion "
                "process to serve. The model has no L2 of its own; the "
                "rack L2 is an optional part of the Origin 3200 and Onyx "
                "3200. A launch that sets it on backs each l2-link serial "
                "line."),
    _definition("l1-controller", "enum", "serial-lines", None, None,
                "Which controller answers a C-brick's or an I-brick's L1 "
                "link: the model (behavioural) or the L1 firmware on its own "
                "board (firmware), which a companion process runs. A launch "
                "backs each of the topology's l1-node-link, l1-signals and "
                "l1-cable serial lines, describes each board from its "
                "l1-board line and backs the console lines that name this "
                "setting only when it asks for firmware.",
                values=["behavioural", "firmware"]),
    _definition("aud1", "boolean", "machine", "aud1", "plain",
                "Fit the AUD1 audio gate array, which reads revision 10, in "
                "place of the HAL1, which reads revision 3."),
    _definition("idle-detect", "boolean", "machine", "idle-detect", "plain",
                "Not hardware: halt a processor that waits in a loop for "
                "memory or an interrupt and wake it when either changes, so "
                "an idle guest does not spin a host core per processor. "
                "Only the guest's timing changes; refused with -icount."),
    _definition("timer-cpu-time", "boolean", "machine", "timer-cpu-time",
                "plain",
                "Not hardware: count the CRIME timer, the O2 flash "
                "windows and the MACE identity line in the vCPU thread's "
                "CPU time, so a host stall does not stretch the guest's "
                "delay loops, end a flash byte load or corrupt the "
                "identity line's pulses. Needs -icount off; refused "
                "with -icount."),
    _definition("poll-sleep", "boolean", "machine", "poll-sleep", "plain",
                "Not hardware: let a processor that keeps reading one "
                "unchanged register in PROM code sleep its host thread, so "
                "a large machine does not spin a host core per waiting "
                "processor."),
    _definition("junk-uart", "boolean", "machine", "junk-uart", "plain",
                "A debug input: fit the Hub's junk-bus UART, a bring-up "
                "serial port no shipped machine is known to have."),
    _definition("rm-count", "enum", "machine", "rm-count", "plain",
                "The raster managers of the default graphics pipe; a pipe "
                "given with -device takes rm-count= itself.",
                values=["1", "2", "4"]),
    _definition("pixel-depth", "enum", "global", "pixel-depth", "plain",
                "The pixel depth of every InfiniteReality pipe the launch "
                "fits: the power-up depth when unset. A depth the pipe's "
                "pixel memory cannot hold is refused.",
                device="sgi-kona", values=["small", "medium"]),
    _definition("display", "enum", "global", "display", "plain",
                "The display generator of every InfiniteReality pipe the "
                "launch fits: the DG5-2, the DG5-8, or the DG5-2 with its "
                "GVO option board. The pipe's own catalogue value when "
                "unset. A pipe slot that does not offer the value refuses "
                "it.", device="sgi-kona",
                values=["dg5-2", "dg5-8", "dg5-2-gvo"]),
]

# The firmware's own names for the switch values; a launch ORs the
# ones it names.
DIP_SWITCH_NAMES = {
    "no-diag": 0x01, "heavy-diag": 0x02, "mfg-diag": 0x03, "verbose": 0x04,
    "global-pod": 0x08, "local-pod": 0x10, "no-mem-pod": 0x18,
    "default-env": 0x20, "bypass-io6": 0x40, "no-global-master": 0x80,
}
_DIP_SWITCH_NOTES = {
    "no-diag": "skip the PROM's power-on diagnostics",
    "global-pod": "stop in power-on diagnostics mode on a machine of several "
                  "node boards, which arbitrates across its modules",
    "local-pod": "stop in power-on diagnostics mode on a machine of one node "
                 "board",
}

# Where each default comes from, and how well that is known. The mark is
# the manual page's word for the fact, for the value a description shows.
# DEFAULT_BASIS says where the value is read from; the properties page
# prints it. A default whose value has no entry here is refused, so a new
# default needs its basis written down or must be left out.
DEFAULT_BASIS = {
    "board-id-word": (
        "The topology's :term:`Bedrock` record in the model file, or for an Origin "
        "3000 the board-id-word of the processor option it "
        "selects. The C-brick words are marked in "
        "hardware/bricks.rst; the other machines' in the board identity "
        "inputs of ip35.rst and ip53.rst, whose product-code bits are a "
        "software expectation and whose low bits are a model choice."),
    "prid": (
        "The processor assembly in the model file, for the part revision "
        "the product's inventory prints. The Origin 3000's R14000 values "
        "are marked in hardware/bricks.rst; no product's raw PRId was "
        "read."),
    "fpu-id": (
        "The processor assembly in the model file, for the FPU revision "
        "the product's inventory prints; not a raw read."),
    "flash-select": (
        "The Octane board's flash record in the model file, a model "
        "choice; see ip30.rst."),
    "flash-strap": (
        "The Octane board's flash record in the model file, a model "
        "choice; see ip30.rst."),
    "io9-ethernet-first": (
        "The machine property's own default, off: SCSI at device 3 and "
        "Ethernet at 4, as one Usenet console capture of a 3300 shows. "
        "altix3000.rst rates that observed; this table has no observed "
        "value, so it shows the nearest one below established."),
    "aud1": (
        "The machine property's own default, off: the HAL1 gate array, "
        "revision 3. An approximation: which board revision gives 3 or 10 is "
        "unknown, and the model picks 3, which more of the counted post "
        "snippets print (hardware/hal1.rst). Software cannot tell the two "
        "apart."),
    "debug-switches": (
        "The sgi-l1 device's own default; the stock :term:`PROM`'s read of the "
        "word is marked in hardware/l1.rst."),
    "password-clear-input": (
        "The level the release boot matrix and recent model runs use, 0, so "
        "an approximation; IRIX reaches its login at both levels, and "
        "whether the O2 fits the input, and its level, is unknown "
        "(hardware/mace.rst). Approximated; the owner decided the default "
        "2026-11-29 and set it to 0 on 2026-12-02."),
    "rom-at29c040a-protection": (
        "The shipped Atmel part has protection off (hardware/at29c040a.rst), "
        "but the board's own power-up state is unknown, so an "
        "approximation. Approximated, approved by the owner 2026-11-29."),
    "rom-at29c040a-lower-lock": (
        "The state every working O2 boot has used, so an approximation; the "
        "board's lock states are unknown (hardware/at29c040a.rst). "
        "Approximated, approved by the owner 2026-11-29."),
    "rom-at29c040a-upper-lock": (
        "The state every working O2 boot has used, so an approximation; the "
        "board's lock states are unknown (hardware/at29c040a.rst). "
        "Approximated, approved by the owner 2026-11-29."),
    "rm-count": (
        "The default pipe's own value in the model file: the one captured "
        "Onyx 3000 inventory prints two RM10 boards on each IR3 pipe, a "
        "different configuration, and no source gives an Onyx 3400's "
        "shipped count (hardware/kona.rst)."),
    "idle-detect": (
        "The machine property's own default, off. An approximation: a woken "
        "processor resumes up to one poll period after the store that ends "
        "its wait (hardware/r10000.rst)."),
    "origin300-l1cmd-compat": (
        "The machine property's own default, off; the commands it "
        "enables are an approximation (hardware/l1.rst)."),
    "timer-cpu-time": (
        "The machine property's own default, off. An approximation: guest "
        "time advances only while the vCPU thread runs (hardware/crime.rst)."),
    "poll-sleep": (
        "The machine's own default: on from 128 processors, off below. "
        "An approximation, since a waiting processor sees a "
        "change up to a millisecond late (hardware/bedrock.rst)."),
    "l1-controller": (
        "A launch choice, so an approximation: the default is today's "
        "behaviour, the model's L1, while a real C-brick runs the "
        "firmware, which a launch opts into (hardware/l1.rst)."),
    "l2-controller": (
        "No L2 answers unless a launch backs the links, so off; an "
        "approximation. A rack with an R-brick holds an L2, and it is "
        "optional on the Origin 3200 and Onyx 3200 "
        "(hardware/l1-l2-link.rst, which also lists the topologies the "
        "PROM has booted with one)."),
}


def default_provenance(machine: str, name: str, value: str) -> str:
    """How well @value is known as @machine's default for property @name:
    established, inferred, approximated, per DEFAULT_BASIS."""
    if name == "board-id-word":
        if machine == "origin3000":
            # The 400 MHz row (2) and the 500 and 800 MHz PIMMs (1, 5) are
            # model choices; the 600 MHz PIMM's 3 is inferred.
            return {"1": "approximated", "2": "approximated",
                    "3": "inferred", "5": "approximated"}[value]
        return "approximated"
    if name == "prid" and machine == "origin3000":
        # The R14000 revisions are established for the part; the R12000's
        # follows from the printed revision.
        return {"0xf14": "established", "0xf24": "established",
                "0xe35": "inferred"}[value]
    if name in ("prid", "fpu-id", "rm-count"):
        return "inferred"
    if name == "io9-ethernet-first":
        # One Usenet capture: observed, which this vocabulary lacks.
        return "inferred"
    if name == "aud1":
        # A model choice: which board revision gives which revision is unknown.
        return "approximated"
    if name in ("flash-select", "flash-strap", "debug-switches",
                "origin300-l1cmd-compat", "l1-controller", "l2-controller",
                "gpu", "idle-detect", "poll-sleep", "timer-cpu-time"):
        return "approximated"
    # The state every working O2+ IRIX boot has used; the fitted one is unknown.
    if name in ("password-clear-input", "rom-at29c040a-protection",
                "rom-at29c040a-lower-lock",
                "rom-at29c040a-upper-lock"):
        return "approximated"
    raise KeyError(f"no basis for the default of {name} on {machine}")


# Every machine whose processors idle-detect can park.
_MIPS_MACHINES = ("origin200", "origin2000", "onyx2", "origin300", "fuel",
                  "origin3000", "origin350", "onyx350", "onyx4", "tezro",
                  "octane", "octane2", "o2", "o2plus")

# The boards whose identity records the L1 takes, one chassis-eeprom and one
# board-eeprom each. A two-chassis Origin 300 has an L1 for each chassis; an
# Onyx4's G2 brick has an L1 too, but no record of its own.
_IDENTITY_RECORDS = {
    "fuel": 1, "origin300": 2,
    "origin350": 1, "onyx350": 1, "onyx4": 1, "tezro": 1,
}


def _slots(scope: str, keys: list[str], labels: list[str]) -> dict:
    return {"scope": scope, "keys": keys, "labels": labels}


def _use(name: str, **fields) -> dict:
    return {"name": name, "required": fields.pop("required", False),
            **fields}


def _identity_records(machine: str, topology: dict) -> list[dict]:
    """chassis-eeprom and board-eeprom, keyed by the boards that take one."""
    count = _IDENTITY_RECORDS[machine]
    if machine == "origin300":
        count *= sum(controller["kind"] == "L1"
                     for controller in topology["controllers"])
    keys = [str(i) for i in range(count)]
    labels = ["node 0 node-board"] if count == 1 else [
        f"node {i // 2} {'node-board' if i % 2 == 0 else 'io-board'}"
        for i in range(count)]
    return [_use("chassis-eeprom", slots=_slots("board", keys, labels)),
            _use("board-eeprom", slots=_slots("board", keys, labels))]


def _spd_records(dimms_per_node: int, nodes: int) -> dict:
    count = dimms_per_node * nodes
    return _use("spd-eeprom", slots=_slots(
        "dimm", [str(i) for i in range(count)],
        [f"node {i // dimms_per_node} DIMM {i % dimms_per_node}"
         for i in range(count)]))


def _expansion_records(topology: dict) -> list[dict]:
    keys = [str(record["controller_index"])
            for record in topology.get("io_assemblies", [])
            if record.get("kind") == "ORIGIN300_PCI_EXPANSION"]
    if not keys:
        return []
    return [
        _use("controller-brick-serial", slots=_slots(
            "controller", keys, [f"expansion controller {k}" for k in keys])),
        _use("controller-board-eeprom", slots=_slots(
            "controller-component",
            [f"{c}/{k}" for c in keys for k in range(4)],
            [f"expansion controller {c} component {k}"
             for c in keys for k in range(4)]))]


def _dip_switches() -> dict:
    return _use("dip-switches", choices=[
        {"name": name, "value": value,
         "description": _DIP_SWITCH_NOTES.get(
             name, f"the firmware's {name} switch")}
        for name, value in DIP_SWITCH_NAMES.items()])


def _hex(value: int | None) -> dict:
    return {} if value is None else {"default": f"{value:#x}"}


def _rate(machine: str, uses: list[dict]) -> list[dict]:
    for use in uses:
        if "default" in use:
            use["default-provenance"] = default_provenance(
                machine, use["name"], use["default"])
    return uses


def processor_properties(machine: str, topology: dict,
                         choice: dict) -> list[dict]:
    """The properties whose presence or default depends on the fitted
    processor @choice."""
    assembly = choice["assembly"]
    part = assembly["kind"]
    uses = []
    if topology["generation"] in ("SN1",):
        # A PIMM brings its own board identity word.
        board_id = choice.get("board_id_word")
        if board_id is None:
            board_id = topology["nodes"][0].get("bedrock", {}).get(
                "board_id_word")
        uses.append(_use("board-id-word", **(
            {} if board_id is None else {"default": str(board_id)})))
    if topology["generation"] in ("SN0", "SN1", "IP30"):
        uses.append(_use("prid", **_hex(assembly.get("prid"))))
        if part == "R12000":
            uses.append(_use("fpu-id", **_hex(assembly.get("fpu_prid"))))
    if topology["generation"] == "IP32" and part != "R12000":
        # The R12000's word and its check stay big-endian.
        uses.append(_use("big-endian"))
    if topology["generation"] == "IP12":
        uses.append(_use("aud1", default="off"))
    return _rate(machine, uses)


def topology_properties(machine: str, topology: dict,
                        dimms_per_node: int, nodes: int, cpus: int,
                        serial_lines: list[dict]
                        ) -> tuple[list[dict], list[dict]]:
    """The properties and property groups every processor of @topology
    takes. @nodes and @cpus are the largest population's."""
    generation = topology["generation"]
    uses: list[dict] = []
    groups: list[dict] = []
    if generation == "SN0":
        uses.append(_dip_switches())
    elif generation == "SN1":
        uses += [_use("bedrock-revision"), _use("l1-type-code"),
                 _use("l1-revision")]
    elif generation == "IP30":
        flash = topology["nodes"][0]["flash"]
        uses += [_use(name, default="on" if flash.get(name[6:]) else "off")
                 for name in ("flash-select", "flash-strap")]
    elif generation == "IP32":
        uses += [_use("password-clear-input", default="0"),
                 _use("rom-at29c040a-protection", default="disabled"),
                 _use("rom-at29c040a-lower-lock", default="unlocked"),
                 _use("rom-at29c040a-upper-lock", default="unlocked"),
                 _use("identity-eprom-file"),
                 _use("timer-cpu-time", default="off")]
    if machine in ("origin300", "fuel"):
        uses.append(_use("ioc3-subsystem-id"))
    if machine in _IDENTITY_RECORDS:
        uses += _identity_records(machine, topology)
    if machine == "origin300":
        uses += [_spd_records(dimms_per_node, nodes), _use("brick-serial"),
                 _use("debug-switches", default="0"),
                 _use("origin300-l1cmd-compat", default="off")]
        uses += _expansion_records(topology)
    elif machine == "fuel":
        uses.append(_use("fuel-mac-eeprom"))
        groups.append({"name": "fuel-node-records",
                       "members": ["chassis-eeprom", "board-eeprom"],
                       "rule": "all-or-none"})
        for use in uses:
            if use["name"] in groups[0]["members"]:
                use["group"] = "fuel-node-records"
    elif machine == "origin3000":
        uses.append(_use("poll-sleep", default="on" if
                         cpus >= POLL_SLEEP_DEFAULT_ON_CPUS else "off"))
    elif machine == "altix3000":
        uses.append(_use("io9-ethernet-first", default="off"))
    elif machine == "prism":
        # Entry 1 of the machine's l1-type-code list is the XG2N's.
        uses.append(_use(
            "l1-type-code", required=True, values=["94", "98", "108"],
            slots=_slots("board", ["1"], ["XG2N module L1"])))
    lines = {line.get("setting") for line in serial_lines}
    if "l2-controller" in lines:
        uses.append(_use("l2-controller", default="off"))
    if "l1-controller" in lines:
        uses.append(_use("l1-controller", default="behavioural"))
    if topology["junk_uart"] != -1:
        # Off unless a launch fits it, so there is no default to mark.
        uses.append(_use("junk-uart"))
    slots = (topology.get("graphics") or {}).get("slots", [])
    pipe = next((slot["default"] for slot in slots if slot.get("default")),
                {})
    count = next((setting["value"] for setting in pipe.get("settings", [])
                  if setting["name"] == "rm-count"), None)
    if machine == "origin3000" and count is not None:
        # The default pipe's raster managers; a pipe -device sets its own.
        uses.append(_use("rm-count", default=count))
    if any(family["family"] == "kona" for slot in slots
           for family in slot["families"]):
        # The power-up depth unless a launch asks, which has no name.
        uses.append(_use("pixel-depth"))
        uses.append(_use("display"))
    if machine in _MIPS_MACHINES:
        uses.append(_use("idle-detect", default="off"))
    return _rate(machine, uses), groups
