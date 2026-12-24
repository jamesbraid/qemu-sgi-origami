# SPDX-License-Identifier: BSD-3-Clause

"""The machine inputs a launch may give, written once for the catalogue.

SETTING_DEFINITIONS is the one table of what each setting is: its kind,
the QEMU property it sets and the limits on its value. Kinds and targets
describe QEMU properties, so the table lives beside the code rather than
in the model files, where it could drift from seventeen products.
`offering_settings` then says which of them one offering offers, under
which slot keys, and with what default.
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
                **limits) -> dict:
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
            "description": description, **limits}


SETTING_DEFINITIONS: list[dict] = [
    _definition("chassis-eeprom", "file", "machine", "chassis-eeprom", "list",
                "A captured chassis record for one board's one-wire part.",
                identity=True),
    _definition("board-eeprom", "file", "machine", "board-eeprom", "list",
                "A captured board record for one board's one-wire part.",
                identity=True),
    _definition("spd-eeprom", "file", "machine", "spd-eeprom", "list",
                "A captured SPD record for one DIMM; an empty value means "
                "no record.", allow_empty=True),
    _definition("fuel-mac-eeprom", "file", "machine", "fuel-mac-eeprom",
                "plain", "The Fuel L1's station address image.",
                identity=True, size=512),
    _definition("controller-board-eeprom", "file", "machine",
                "controller-board-eeprom", "keyed-list",
                "A captured board record for one component of an "
                "expansion controller, keyed CONTROLLER/COMPONENT.",
                identity=True),
    _definition("controller-brick-serial", "text", "machine",
                "controller-brick-serial", "keyed-list",
                "The brick serial one expansion controller reports; it "
                "beats brick-serial for that controller.",
                identity=True, **{"min-length": 1, "max-length": 32,
                                  "pattern": _TEXT}),
    _definition("brick-serial", "text", "global", "brick-serial", "plain",
                "The brick serial every system controller reports.",
                device="sgi-l1", identity=True,
                **{"min-length": 1, "max-length": 32, "pattern": _TEXT}),
    _definition("debug-switches", "integer", "global", "debug-switches",
                "plain", "The L1's debug switch word.", device="sgi-l1",
                minimum=0, maximum=65535),
    _definition("origin300-l1cmd-compat", "boolean", "machine",
                "origin300-l1cmd-compat", "plain",
                "Accept the L1 commands the model marks synthetic."),
    _definition("board-id-word", "integer", "machine", "board-id-word",
                "plain", "The Bedrock board identity response.",
                minimum=0, maximum=(1 << 64) - 1),
    _definition("bedrock-revision", "integer", "machine", "bedrock-revision",
                "plain", "The Bedrock revision.", minimum=0, maximum=255),
    _definition("l1-type-code", "integer", "machine", "l1-type-code",
                "plain", "The L1's reported type character.",
                minimum=0, maximum=255),
    _definition("l1-revision", "text", "machine", "l1-revision", "plain",
                "The L1's reported firmware revision, MAJOR.MINOR.PATCH.",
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
                "The processor revision register of the offering's part "
                "(the part's own -cpu property: r10000-prid, r12000-prid, "
                "r14000-prid or r16000-prid).",
                minimum=0, maximum=(1 << 32) - 1),
    _definition("fpu-id", "integer", "cpu", "fpu-id", "plain",
                "The FPU revision register of the offering's part (the "
                "-cpu property r12000-fpu-id).",
                minimum=0, maximum=(1 << 32) - 1),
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
                size=128),
    _definition("dip-switches", "integer", "machine", "elsc-dip-switches",
                "plain", "The system controller's DIP switch word, as "
                "asserted bits.", minimum=0, maximum=255),
    _definition("l2-controller", "boolean", "serial-lines", None, None,
                "Bind the C-brick L1s' L2 links to chardevs for a companion "
                "process to serve. The model has no L2 of its own; the "
                "rack L2 is an optional part of the Origin 3200 and Onyx "
                "3200. A launch backs each of the offering's l2-link serial "
                "lines that names this setting."),
    _definition("l1-controller", "enum", "serial-lines", None, None,
                "Which controller answers a C-brick's or an I-brick's L1 "
                "link: the model (behavioural) or the L1 firmware on its own "
                "board (firmware), which a companion process runs. A launch "
                "backs each of the offering's l1-node-link, l1-signals and "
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

# The firmware's own names for the switch values; podlib-style lookups OR
# the names a launch lists.
DIP_SWITCH_NAMES = {
    "no-diag": 0x01, "heavy-diag": 0x02, "mfg-diag": 0x03, "verbose": 0x04,
    "global-pod": 0x08, "local-pod": 0x10, "no-mem-pod": 0x18,
    "default-env": 0x20, "bypass-io6": 0x40, "no-global-master": 0x80,
}

# Where each default comes from, and how well that is known. The mark is
# the manual page's word for the fact, for the value this offering shows.
# DEFAULT_BASIS says where the value is read from; the settings page
# prints it. A default whose value has no entry here is refused, so a new
# default needs its basis written down or must be left out.
DEFAULT_BASIS = {
    "board-id-word": (
        "The topology's :term:`Bedrock` record in the model file, or for an Origin "
        "3000 offering the board-id-word of the processor option it "
        "selects. The C-brick words are marked in "
        "hardware/bricks.rst; the other products' in the board identity "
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
        "A launch choice, so an approximation either way; the default is "
        "off unless the model file authors one. That a rack with an R-brick "
        "holds an L2 is established, and the L2 is optional on the Origin "
        "3200 and Onyx 3200 (hardware/l1-l2-link.rst), but starting one "
        "rests on model runs, not on those pages. The L2 is the shipped "
        "firmware under qemu-ppc behind a model L1 that drops the L2's "
        "own requests. A default of on is authored only where the PROM has "
        "booted with it; the console output differs from a run without it "
        "in timing, NIC ids and the interleaving of one boot line. The "
        "topologies are listed in hardware/l1-l2-link.rst, which is "
        "written by hand and must change with the model files."),
}


def default_provenance(product: str, name: str, value: str) -> str:
    """How well @value is known as @product's default for setting @name:
    established, inferred, approximated, per DEFAULT_BASIS. An authored
    l2-controller default carries its own rating and never reaches here."""
    if name == "board-id-word":
        if product == "origin3000":
            # The 400 MHz row (2) and the 500 and 800 MHz PIMMs (1, 5) are
            # model choices; the 600 MHz PIMM's 3 is inferred.
            return {"1": "approximated", "2": "approximated",
                    "3": "inferred", "5": "approximated"}[value]
        return "approximated"
    if name == "prid" and product == "origin3000":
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
    raise KeyError(f"no basis for the default of {name} on {product}")


# Every product whose processors idle-detect can park.
_MIPS_PRODUCTS = ("origin200", "origin2000", "onyx2", "origin300", "fuel",
                  "origin3000", "origin350", "onyx350", "onyx4", "tezro",
                  "octane", "octane2", "o2", "o2plus")

_BEDROCK = ("board-id-word", "bedrock-revision", "l1-type-code",
            "l1-revision")


def _slots(scope: str, keys: list[str], labels: list[str]) -> dict:
    return {"scope": scope, "keys": keys, "labels": labels}


def _entry(name: str, **fields) -> dict:
    return {"name": name, "required": fields.pop("required", False),
            **fields}


def _identity_records(offering: dict) -> list[dict]:
    """chassis-eeprom and board-eeprom, keyed by the offering's records."""
    count = max((r["count"] for r in offering["resources"]
                 if r["kind"] == "identity-eeprom"), default=0)
    if not count and offering["product"] in ("origin350", "onyx350",
                                             "onyx4", "tezro"):
        # An IP53 node board's L1 takes the records too, the one board's.
        count = 1
    if not count:
        return []
    keys = [str(i) for i in range(count)]
    if count == 1:
        labels = ["node 0 node-board"]
    else:
        labels = [f"node {i // 2} {'node-board' if i % 2 == 0 else 'io-board'}"
                  for i in range(count)]
    return [_entry("chassis-eeprom", slots=_slots("board", keys, labels)),
            _entry("board-eeprom", slots=_slots("board", keys, labels))]


def _spd_records(offering: dict) -> list[dict]:
    count = max((r["count"] for r in offering["resources"]
                 if r["kind"] == "spd-eeprom"), default=0)
    if not count:
        return []
    per_node = offering["dimms-per-node"][0]
    keys = [str(i) for i in range(count)]
    labels = [f"node {i // per_node} DIMM {i % per_node}"
              for i in range(count)]
    return [_entry("spd-eeprom", slots=_slots("dimm", keys, labels))]


def _expansion_controllers(topology: dict) -> list[int]:
    return [record["controller_index"]
            for record in topology.get("io_assemblies", [])
            if record.get("kind") == "ORIGIN300_PCI_EXPANSION"]


def offering_settings(offering: dict, topology: dict,
                      default_prid: int | None,
                      default_fpu: int | None,
                      option_board_id: int | None = None,
                      l2_default: dict | None = None
                      ) -> tuple[list[dict], list[dict]]:
    """The settings and setting groups @offering offers, in definition
    order. @topology is the compiled record; the processor registers'
    defaults come from the offering's own processor, and the board
    identity word from the processor option it selects when that option
    carries one (a PIMM brings its own), else from the topology's first
    node. @l2_default is the model's authored `l2_controller` record, if
    any: it sets the default and its rating for that topology."""
    product = offering["product"]
    part = offering["processor"]["part"]
    chosen: list[dict] = []
    groups: list[dict] = []

    def prid_entries() -> list[dict]:
        found = [_entry("prid", **({} if default_prid is None else
                                   {"default": f"{default_prid:#x}"}))]
        if part == "R12000":
            found.append(_entry("fpu-id", **(
                {} if default_fpu is None else
                {"default": f"{default_fpu:#x}"})))
        return found

    def node_board(name: str):
        if option_board_id is not None:
            return option_board_id
        slot = topology["nodes"][0]
        value = slot.get("bedrock", {}).get("board_id_word")
        return value if name == "board-id-word" else None

    if product == "origin200":
        chosen += prid_entries() + [_dip_switches(offering)]
    elif product in ("origin2000", "onyx2"):
        chosen += prid_entries() + [_dip_switches(offering)]
    elif product in ("origin300", "fuel"):
        board_id = node_board("board-id-word")
        chosen += [_entry("board-id-word", **(
            {} if board_id is None else {"default": str(board_id)}))]
        chosen += [_entry(name) for name in _BEDROCK[1:]]
        chosen += [_entry("ioc3-subsystem-id")]
        chosen += prid_entries() + _identity_records(offering)
        if product == "origin300":
            chosen += _spd_records(offering)
            chosen += [_entry("brick-serial"),
                       _entry("debug-switches", default="0"),
                       _entry("origin300-l1cmd-compat", default="off")]
            controllers = _expansion_controllers(topology)
            if controllers:
                keys = [str(c) for c in controllers]
                chosen += [
                    _entry("controller-brick-serial", slots=_slots(
                        "controller", keys,
                        [f"expansion controller {k}" for k in keys])),
                    _entry("controller-board-eeprom", slots=_slots(
                        "controller-component",
                        [f"{c}/{k}" for c in keys for k in range(4)],
                        [f"expansion controller {c} component {k}"
                         for c in keys for k in range(4)]))]
        else:
            chosen += [_entry("fuel-mac-eeprom")]
            for entry in chosen:
                if entry["name"] in ("chassis-eeprom", "board-eeprom"):
                    entry["group"] = "fuel-node-records"
            groups.append({"name": "fuel-node-records",
                           "members": ["chassis-eeprom", "board-eeprom"],
                           "rule": "all-or-none"})
    elif product == "origin3000":
        board_id = node_board("board-id-word")
        chosen += [_entry("board-id-word", **(
            {} if board_id is None else {"default": str(board_id)}))]
        chosen += [_entry(name) for name in _BEDROCK[1:]]
        chosen += prid_entries()
        chosen.append(_entry(
            "poll-sleep",
            default="on" if offering["smp"] >= POLL_SLEEP_DEFAULT_ON_CPUS
            else "off"))
        if l2_default is not None:
            # The model states the default, so it states its rating too.
            chosen.append(_entry(
                "l2-controller", default=l2_default["default"],
                **{"default-provenance": l2_default["rating"]}))
        elif not topology["routers"]:
            # An L2 is optional without an R-brick (the Origin 3200 and
            # Onyx 3200) and standard with one.
            chosen.append(_entry("l2-controller", default="off"))
    elif product in ("origin350", "onyx350", "onyx4", "tezro"):
        board_id = node_board("board-id-word")
        chosen += [_entry("board-id-word", **(
            {} if board_id is None else {"default": str(board_id)}))]
        chosen += [_entry(name) for name in _BEDROCK[1:]]
        chosen += prid_entries() + _identity_records(offering)
    elif product in ("octane", "octane2"):
        flash = topology["nodes"][0]["flash"]
        for name in ("flash-select", "flash-strap"):
            chosen.append(_entry(
                name, default="on" if flash.get(name[6:]) else "off"))
        chosen += prid_entries()
    elif product == "altix3000":
        chosen.append(_entry("io9-ethernet-first", default="off"))
    elif product == "indigo" and part == "R3000A":
        chosen.append(_entry("aud1", default="off"))
    elif product == "prism":
        # Entry 1 of the machine's l1-type-code list is the XG2N's.
        chosen.append(_entry(
            "l1-type-code", required=True, values=["94", "98", "108"],
            slots=_slots("board", ["1"], ["XG2N module L1"])))
    elif product in ("o2", "o2plus"):
        chosen += [_entry("password-clear-input", default="0"),
                   _entry("rom-at29c040a-protection", default="disabled"),
                   _entry("rom-at29c040a-lower-lock", default="unlocked"),
                   _entry("rom-at29c040a-upper-lock", default="unlocked"),
                   _entry("identity-eprom-file")]
        if part != "R12000":
            # Optional; the CPU property's own default, on, is the shipped
            # machine. The R12000's word and its check stay big-endian.
            chosen.append(_entry("big-endian"))
        chosen.append(_entry("timer-cpu-time", default="off"))
    if topology["junk_uart"] != -1:
        # Off unless a launch fits it, so there is no default to mark.
        chosen.append(_entry("junk-uart"))
    default_pipe = next((slot["default"] for slot in
                         (topology.get("graphics") or {}).get("slots", [])
                         if slot.get("default")), None)
    count = next((setting["value"] for setting in
                  (default_pipe or {}).get("settings", [])
                  if setting["name"] == "rm-count"), None)
    if product == "origin3000" and count is not None:
        # The default pipe's raster managers; a pipe -device sets its own.
        chosen.append(_entry("rm-count", default=count))
    if any(family.get("family") == "kona"
           for slot in (topology.get("graphics") or {}).get("slots", [])
           for family in slot.get("families", [])):
        # Off unless a launch asks, so there is no default to mark.
        chosen.append(_entry("pixel-depth"))
        chosen.append(_entry("display"))
    if any(line.get("setting") == "l1-controller"
           for line in offering["serial-lines"]):
        chosen.append(_entry("l1-controller", default="behavioural"))
    if product in _MIPS_PRODUCTS:
        chosen.append(_entry("idle-detect", default="off"))
    for entry in chosen:
        if "default" in entry and "default-provenance" not in entry:
            entry["default-provenance"] = default_provenance(
                product, entry["name"], entry["default"])
    return chosen, groups


def _dip_switches(offering: dict) -> dict:
    pod = 0x08 if offering["nodes"] > 1 else 0x10
    choices = [{"name": name, "value": value,
                "description": f"the firmware's {name} switch"}
               for name, value in DIP_SWITCH_NAMES.items()]
    choices += [
        {"name": "pod", "value": pod, "description":
         "power-on diagnostics mode: " + (
             "global POD, which a multi-node machine arbitrates across its "
             "modules" if pod == 0x08 else "local POD, which a single-node "
             "machine arbitrates itself")},
        {"name": "skip-prom-diags", "value": 0x01,
         "description": "skip the PROM's power-on diagnostics"}]
    return _entry("dip-switches", choices=choices)
