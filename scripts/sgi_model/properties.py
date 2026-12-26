# SPDX-License-Identifier: BSD-3-Clause

"""The properties a machine takes beyond its size and fitted parts.

PROPERTY_DEFINITIONS says once what each property is: its kind, the QEMU
option that sets it, the part of the machine it describes and the limits
on its value. Which of them one machine takes, under which slot keys and
with which default, depends on what is fitted: hw/mips/sgi/sgi-describe.c
works it out.
"""

from __future__ import annotations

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
    _definition("xg2n-type-code", "integer", "machine", "l1-type-code",
                "list", "The type character the Prism's XG2N L1 reports.",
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
    _definition("iris-renderer", "boolean", "machine", "iris-renderer",
                "plain",
                "Not hardware: draw with the CRIME renderer that iris "
                "shares, in place of the model's own. Needs a "
                "little-endian host."),
    _definition("vice", "boolean", "machine", "vice", "plain",
                "Fit the VICE imaging engine, which every O2 has. Its "
                "processors run, and IRIX's JPEG conversion uses it."),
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

# Where the value of each default is read from, for the properties page. A
# default without an entry fails tests/qtest/sgi-machine-describe-test.
DEFAULT_BASIS = {
    "board-id-word": (
        "The node's Bedrock record in the model file, or for an Origin "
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
        "The sgi-l1 device's own default; the stock PROM's read of the "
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
    "iris-renderer": (
        "The machine property's own default, off: the model's own renderer "
        "stays the default until a guest shows the iris one matches it "
        "(hardware/crime.rst)."),
    "vice": (
        "The machine property's own default, off, until the engine "
        "finishes a job within IRIX's one-second limit without "
        "instruction counting and its decoded pictures are checked "
        "(hardware/vice.rst)."),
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
