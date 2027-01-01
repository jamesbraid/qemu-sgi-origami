# SPDX-License-Identifier: BSD-3-Clause

"""Describe each machine type as something to configure.

`SGIMachine` in qapi/sgi-machines.json: its standard sizes, and the
processors its node boards take. The parts of one exact machine
(`SGIMachineParts`) follow from its build record, and QEMU works them out
(hw/mips/sgi/sgi-describe.c), except on the small machines whose record does
not hold them: `fixed_parts` lists theirs.
"""

from __future__ import annotations

from .model_compile import CompileError
from .registry import AUDIO, HOSTID_SOURCES, USB_INPUT, clock_record


# The processors named by their CPU type, not by a family and a clock.
ITANIUM = ("MADISON", "MONTECITO", "MONTVALE")


def processor_id(assembly: dict) -> str:
    """The assembly's own id, or one made from its part, clock and cache
    where the model file names only the socket it sits in."""
    if assembly["id"] != "cpu0":
        return assembly["id"]
    return (f"{assembly['kind'].lower()}-{assembly['clock_hz'] // 10**6}mhz-"
            f"{assembly['cache_mib']}mb")


def _choices(topology: dict) -> list[dict]:
    """Every processor a launch of @topology may select, the default first.
    One with no processor options offers only its nodes' own part."""
    if "processor_options" in topology:
        return topology["processor_options"]
    node = topology["nodes"][0]
    return [{"assembly": node["cpu_slots"][0]["assembly"],
             "accepted_memory_mib": node["accepted_memory_mib"]}]


def processors(topologies: list[dict], cpus: list[int] | None = None
               ) -> list[dict]:
    """The `SGIProcessor`s the node boards of @topologies take, the first
    the default. @cpus is how many a node board may have, where its record
    lists only those of the machine it is cut from."""
    result: dict[str, dict] = {}
    for topology in topologies:
        counts = cpus or sorted(
            {count for row in topology["node_populations"]
             for population in row["supported_cpu_populations"]
             for count in population}, reverse=True)
        for choice in _choices(topology):
            assembly = choice["assembly"]
            allowed = choice.get("cpus_per_node") or counts
            entry = result.setdefault(processor_id(assembly), {
                "id": processor_id(assembly), "default": not result,
                "cpu-type": (assembly["id"] if assembly["kind"] in ITANIUM
                             else assembly["kind"]),
                "clock-hz": assembly["clock_hz"],
                "cache-mib": assembly["cache_mib"],
                **({"prid": assembly["prid"]}
                   if assembly.get("prid") is not None else {}),
                "cpus-per-node": [],
                "memory": {
                    "accepted-mib": list(choice["accepted_memory_mib"]),
                    "default-mib": sum(topology["nodes"][0]["bank_mib"])}})
            entry["cpus-per-node"] = sorted(
                {*entry["cpus-per-node"],
                 *(n for n in counts if not n or n in allowed)}, reverse=True)
    return list(result.values())


def _sizes(topologies: list[dict]) -> list[dict]:
    """The standard configurations of a machine built from @topologies, in
    the order QEMU tries them."""
    sizes = []
    for topology in topologies:
        for row in topology["node_populations"]:
            if row["grade"] == "UNKNOWN":
                continue
            for population in row["supported_cpu_populations"]:
                size = {"smp": sum(population), "nodes": len(population)}
                if size not in sizes:
                    sizes.append(size)
    return sizes


def describe_machine(name: str, spec: dict, topologies: list[dict]) -> dict:
    """The `SGIMachine` of @name. A machine assembled from modules gets its
    sizes from QEMU, and @topologies is what its node boards come from."""
    family = spec["family"]
    composed = "builds" not in spec
    return {
        "name": name,
        "description": spec["description"],
        "sizes": [] if composed else _sizes(topologies),
        "processors": processors(topologies, spec.get("cpus")),
        **({"modules": spec["modules"]} if "modules" in spec else {}),
        **({"max-modules": spec.get("max-modules", 1)}
           if "modules" in spec and not composed else {}),
        **({"audio": AUDIO[family]} if family in AUDIO else {}),
        "usb-input": family in USB_INPUT,
        "hostid-source": HOSTID_SOURCES[family],
        "clock": clock_record(family),
    }


# ---- The parts of the machines whose record does not hold them ----

# The SAS bus of each product that fits a SAS controller; the model says
# whether it does. hw/ia64/sgi-altix4700.c: eight targets are an approximation.
_SAS_BUSES = {
    "altix330": {"type": "sas", "bus": "scsi.0", "targets": [0, 1, 2, 3],
                 "boot-target": 1},
    "altix4700-iru": {"type": "sas", "bus": "scsi.0",
                      "targets": list(range(8)), "boot-target": 0}}
# hw/ia64/sgi-altix330.c takes an IDE CD at unit 0.
_ALTIX330_IDE_BUS = {"type": "ide", "bus": "ide.0", "targets": [0]}
# The base I/O blade's SAS controller has eight ports.
_SHUB2_BUSES = [
    {"type": "sas", "bus": "scsi.0", "targets": list(range(8)),
     "boot-target": 1}]
# The IO9's ISP12160: the PROM boots the first of its two channels.
_IO9_BUSES = [
    {"type": "scsi", "bus": "scsi.0", "targets": list(range(1, 16)),
     "boot-target": 1},
    {"type": "scsi", "bus": "scsi.1", "targets": []}]


def _ia64_scsi_buses(topology: dict) -> list:
    """The buses of the storage controllers the model fits."""
    controllers = topology["scsi_hbas"]
    buses = []
    if "mptsas1064" in controllers:
        buses.append(_SAS_BUSES[topology["name"]])
    if "sii680" in controllers:
        buses.append(_ALTIX330_IDE_BUS)
    if "isp12160" in controllers:
        buses.extend(_IO9_BUSES)
    return buses


# The address prefix QEMU's own NICs have; the launcher adds the emu-id.
_JAZZ_EMU_ID_MAC_PREFIX = "52:54:00"
# The PROM's configuration check needs SGI's 08:00:69 block.
_VISWS_EMU_ID_MAC_PREFIX = "08:00:69"

# The Octane's PCI shoehorn as Octane inventories print it; a photographed
# label says -002 revision B.
_IP30_PCI_SHOEHORN = {
    "product": "pci-shoehorn",
    "description": "a PCI shoehorn with its one PCI slot empty",
    "kind": "device", "device": "sgi-pci-shoehorn",
    "properties": [{"name": "board-part", "value": "030-1275-004"},
                   {"name": "board-revision", "value": "A"},
                   {"name": "flash-empty-reads-high", "value": "true"},
                   {"name": "first-slot", "value": "1"},
                   {"name": "slots", "value": "1"}]}
_IP30_PCI_CAGE = {
    "product": "pci-cage",
    "description": "the Octane PCI module, three PCI slots",
    "kind": "device", "device": "sgi-octane-pci-cage", "properties": []}

_IP32_BOARD_SLOTS = [
    # The product is the card the model has been run with, not a limit.
    {"name": "pci",
     "description": "the O2's PCI option slot, PCI device 3",
     "placement": [{"name": "bus", "value": "mace.0"},
                   {"name": "addr", "value": "3"}],
     "products": [{"product": "lsi53c810", "kind": "device",
                   "device": "lsi53c810",
                   "description": "an LSI 53C810 PCI SCSI card",
                   "properties": []}]},
    {"name": "flatpanel",
     "description": "the O2's flat-panel connector, on GBE's flat-panel "
                    "I2C bus",
     "placement": [{"name": "bus", "value": "i2cfp"}],
     "products": [{"product": "1600sw-flat-panel-adapter", "kind": "device",
                   "device": "sgi-o2-1600sw-flat-panel-adapter",
                   "description": "the 1600SW flat-panel adapter board",
                   "properties": []}]}]


def _store(name: str, size: int, initial: str = "zero", **fields) -> dict:
    return {"name": name, "size": size, "read-only": False,
            "initial": initial, **fields}


def _nic(kind: str, model: str, interface: str | None, mac: dict) -> dict:
    return {"kind": kind, "nic-model": model, "nic-mac-option": "macaddr",
            "index": 0, **({"interface": interface} if interface else {}),
            "default": True, "required": False,
            "mac": {"derived": True, **mac}}


# The address QEMU gives with mac= unset and the serial 0
# (include/hw/mips/sgi/sgi-board-identity.h).
_DEFAULT_MAC = {"machine-property": "mac", "offset": 0,
                "default-address": "08:00:69:e1:00:00"}


def _line(name: str, kind: str, serial: int, node: int = 0) -> dict:
    return {"name": name, "chardev": name.replace("-", "_"), "kind": kind,
            "node": node, "serial": serial}


def _use(name: str, default: str | None = None,
         provenance: str = "approximated", **fields) -> dict:
    return {"name": name, "required": False,
            **({"default": default, "default-provenance": provenance}
               if default is not None else {}), **fields}


def _ip30_parts(topology: dict) -> dict:
    flash = topology["nodes"][0]["flash"]
    names = sorted((slot["name"] for slot in topology["graphics"]["slots"]),
                   key=lambda name: int(name.rpartition("-")[2]))
    slots = [(name, "an XIO slot", _IP30_PCI_SHOEHORN) for name in names]
    slots.append(("widget-13", "the PCI module's Crossbow port",
                  _IP30_PCI_CAGE))
    return {
        "stores": [_store("node0-flash", flash["size"], "boot-prom"),
                   # include/hw/rtc/ds1685.h.
                   _store("nvram0", 512), _store("nvram0-clock", 24)],
        "board-slots": [
            {"name": name, "description": text,
             "placement": [{"name": "slot", "value": name}],
             "products": [product]} for name, text, product in slots],
        # The PROM and IRIX walk IDs 1 to 3 on the internal bus and 1 to 15
        # on the external one, so a disk elsewhere is not seen at boot.
        "scsi-buses": [
            {"type": "scsi", "bus": "scsi.0", "targets": [1, 2, 3],
             "boot-target": 1},
            {"type": "scsi", "bus": "scsi.1", "targets": list(range(1, 16)),
             "boot-target": 1}],
        "networks": [_nic("ioc3-ethernet", "sgi-ioc3-eth", "ef0",
                          _DEFAULT_MAC)],
        "serial-lines": [_line("ioc3-a", "console", 0),
                         _line("ioc3-b", "second-port", 1),
                         _line("ioc3-a-record", "record", 2),
                         _line("ioc3-b-record", "record", 3)],
        "properties": [
            _use(name, "on" if flash.get(name[6:]) else "off")
            for name in ("flash-select", "flash-strap")]
        + [_use("idle-detect", "off")]}


def _ip32_parts(_topology: dict) -> dict:
    return {
        # include/hw/mips/sgi/o2-rom.h's array and state, then the DS1685's.
        "stores": [_store("node0-flash", 512 * 1024, "boot-prom"),
                   _store("node0-flash-state", 512),
                   _store("nvram0", 512), _store("nvram0-clock", 24)],
        "board-slots": _IP32_BOARD_SLOTS,
        # hw/mips/sgi/o2.c's o2_scsi_last_target; 0 is the controllers' own.
        "scsi-buses": [
            {"type": "scsi", "bus": "aic0.0", "targets": list(range(1, 7)),
             "boot-target": 1},
            {"type": "scsi", "bus": "aic1.0", "targets": list(range(1, 16))}],
        "networks": [_nic("mace-ethernet", "sgi-mace-eth", "ec0",
                          _DEFAULT_MAC)],
        "serial-lines": [_line("mace-a", "console", 0),
                         _line("mace-b", "second-port", 1)],
        "properties": [
            _use("password-clear-input", "0"),
            _use("rom-at29c040a-protection", "disabled"),
            _use("rom-at29c040a-lower-lock", "unlocked"),
            _use("rom-at29c040a-upper-lock", "unlocked"),
            _use("identity-eprom-file"), _use("iris-renderer", "off"),
            _use("vice", "on", "established"),
            _use("idle-detect", "off")]}


def _indigo_parts(_topology: dict) -> dict:
    return {
        # The HPC1's serial EEPROM; the PROM is an EPROM, bound by -bios.
        "stores": [_store("nvram0", 256)],
        # Both PROMs boot an install CD only in 512-byte blocks.
        "scsi-buses": [{"type": "scsi", "bus": "scsi.0",
                        "targets": list(range(1, 8)), "boot-target": 1,
                        "cdrom-block-size": 512}],
        "networks": [_nic("seeq8003-ethernet", "seeq8003", "ec0",
                          _DEFAULT_MAC)],
        "serial-lines": [_line("serial-1", "console", 0),
                         _line("serial-2", "second-port", 1)],
        "properties": []}


def _jazz_parts(_topology: dict) -> dict:
    return {
        # The ds1225y has no block node: it takes a file name as a global.
        "stores": [_store("nvram0", 0x2000, bind={
            "kind": "global", "device": "ds1225y", "property": "filename",
            "form": "plain"})],
        "scsi-buses": [{"type": "scsi", "bus": "scsi.0",
                        "targets": list(range(7)), "boot-target": 0}],
        "networks": [_nic("dp83932-ethernet", "dp83932", None,
                          {"emu-id-prefix": _JAZZ_EMU_ID_MAC_PREFIX})],
        "serial-lines": [_line("jazz-a", "console", 0),
                         _line("jazz-b", "second-port", 1)],
        "properties": []}


def _visws_parts(topology: dict) -> dict:
    # The 540 has the primary IDE channel only (docs/system/i386/sgi/
    # visual-workstation.rst, "Products"). Each takes a disk and a CD.
    channels = 2 if topology["name"] == "visws320" else 1
    return {
        # The flash image comes in by -bios and the machine keeps no store.
        "stores": [],
        "scsi-buses": [{"type": "ide", "bus": f"ide.{channel}",
                        "targets": [0, 1]} for channel in range(channels)],
        "networks": [_nic("i82557-ethernet", "i82557b", None,
                          {"emu-id-prefix": _VISWS_EMU_ID_MAC_PREFIX})],
        # With -bios the PROM's console is the first serial port.
        "serial-lines": [_line("serial-1", "console", 0),
                         _line("serial-2", "second-port", 1)],
        "properties": []}


def _ia64_parts(topology: dict) -> dict:
    """An Altix 330, Altix 3300 or Prism."""
    name = topology["name"]
    prism = name == "prism-power"
    return {
        # include/hw/ia64/sgi-shub.h's SGI_SHUB_PROM_FLASH_SIZE.
        "stores": [_store(f"node{node}-flash", 8 * 1024 * 1024, "boot-prom")
                   for node in range(len(topology["nodes"]))],
        "scsi-buses": _ia64_scsi_buses(topology),
        # One default NIC per machine that fits a BCM5704; no source gives an
        # Altix station address.
        "networks": [
            _nic("bcm5701-ethernet", "bcm570x", "eth0",
                 {**_DEFAULT_MAC, "default-provenance": "approximated"})]
        if topology["nic_nodes"] else [],
        "serial-lines": [_line("l1", "console", 0)] + (
            [_line("l1-node1", "system-controller", 1, 1)] if prism else []),
        "properties": (
            # Entry 1 of the machine's l1-type-code list is the XG2N's.
            [_use("xg2n-type-code", "98", "inferred",
                  values=["94", "98", "108"],
                  slots={"scope": "board", "keys": ["1"],
                         "labels": ["XG2N module L1"]})] if prism else
            # One console capture of a 3300 shows it.
            [_use("io9-ethernet-first", "off", "inferred")]
            if name == "altix3300" else [])}


def _shub2_parts(topology: dict) -> dict:
    """An Altix 4700 or 450. The 450's flash is kept in no store. Each
    compute blade has a console of its own; the first one's runs the EFI
    shell."""
    altix4700 = topology["name"] == "altix4700-iru"
    return {
        # The 4700's flash holds the PROM's variables (the PROM is -bios).
        "stores": ([_store("node0-flash", 4 * 1024 * 1024, "shub2-flash")]
                   if altix4700 else []),
        # The 4700's layers fit the controller and the card, so the model
        # says whether to list them; the 450's layers fit neither.
        "scsi-buses": (_ia64_scsi_buses(topology) if altix4700
                       else _SHUB2_BUSES),
        "networks": [
            _nic("bcm5701-ethernet", "bcm570x", "eth0",
                 {**_DEFAULT_MAC, "default-provenance": "approximated"})]
        if topology["nic_nodes"] or not altix4700 else [],
        "serial-lines": [_line("l1", "console", 0)] + [
            _line(f"l1-node{node}", "system-controller", node, node)
            for node in range(1, len(topology["nodes"]))],
        "properties": []}


_FIXED_PARTS = {
    "IP30": (_ip30_parts, "ip30-prom"), "IP32": (_ip32_parts, "ip32-prom"),
    "IP20": (_indigo_parts, "ip20-prom"), "IP12": (_indigo_parts, "ip12-prom"),
    "JAZZ": (_jazz_parts, "arc-prom"), "IA64": (_ia64_parts, "snprom"),
    "VISWS": (_visws_parts, "visws-prom"),
}


def fixed_parts(topology: dict) -> dict | None:
    """The parts of the machine @topology is, or None where its build record
    says enough for QEMU to work them out."""
    generation = topology["generation"]
    if generation not in _FIXED_PARTS:
        return None
    describe, firmware = _FIXED_PARTS[generation]
    if topology["nodes"][0]["asic_kind"] == "SHUB2":
        describe, firmware = _shub2_parts, "snprom-shub2"
    parts = describe(topology)
    # QEMU leaves out the serial lines of absent nodes, but no other part.
    if len(topology["node_populations"]) != 1 and parts["stores"]:
        raise CompileError(f"'{topology['name']}' has several node counts")
    # Not made of modules: a part's own name is the machine's.
    for key in ("stores", "serial-lines", "board-slots"):
        if key in parts:
            parts[key] = [{**part, "local-name": part["name"]}
                          for part in parts[key]]
    return {
        **parts,
        "firmware": [{
            "name": "boot-prom", "kind": firmware, "required": True,
            "size": topology["nodes"][0]["flash"]["size"],
            **({"property": "rom-image"} if generation == "IP32" else {})}],
        "property-groups": []}
