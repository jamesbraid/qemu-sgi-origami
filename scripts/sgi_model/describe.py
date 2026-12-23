# SPDX-License-Identifier: BSD-3-Clause

"""Describe each machine type as something to configure.

One public record per topology (`SGITopology` in qapi/sgi-machines.json):
the processor populations, processors and memory it accepts, the stores
and firmware it needs, and the buses, networks, serial lines, slots and
properties a launch may use. Anything that depends on the node count is
one entry with the smallest count it appears at. Names of retail
products, asset paths and command lines belong to the launcher.
"""

from __future__ import annotations

from .model_compile import CompileError
from .model_emit import _enum
from .properties import processor_properties, topology_properties
from .registry import AUDIO, HOSTID_SOURCES, TABLET, USB_INPUT, clock_record


# Target zero is reserved for the host initiator. The adapter kind sets the
# target range. The two ISP1040 channels stay at the narrow bound because
# their individual widths are unresolved. ISP12160 supports wide Ultra3.
# These ranges are device constants shared by every configuration. Keyed
# by the catalogue's spelling of the kind (`_enum`), because the compiler
# writes a Hub or Bedrock board's function kinds as `ISP12160` and an IO9's
# as its hardware kind, `isp12160`.
_SCSI_TARGETS = {
    "isp1040": list(range(1, 8)),
    # The ESP's own id is 7, so 0 is a disk's (hw/scsi/esp.c ESP_MAX_DEVS).
    "esp": list(range(0, 7)),
    "isp12160": list(range(1, 16)),
    # The part's four phys, each one disk; the SAS1068 model takes 0 to 7.
    "mptsas1064": list(range(4)),
    # A loop disk's target is its loop ID, any loop port address.
    "qlogic-isp2200": list(range(0, 0x7e)),
}


# The Octane and Octane2 PROM and IRIX walk only IDs 1 to 3 on the first
# onboard controller (the internal bus, three SCA bays) and IDs 1 to 15 on
# the second (the external connector), so a disk elsewhere is not seen at
# boot. Listed per adapter, in fill order: a launcher takes the next free
# ID of the first adapter, then of the next. An adapter with no entry here
# is an error, not a default. See the IP30 manual page.
_IP30_SCSI_TARGETS = {0: list(range(1, 4)), 1: list(range(1, 16))}


# Adapters whose bus is not plain SCSI. A disk on a Fibre Channel private
# loop is a loop port and needs the port_wwn and wwn names that port has; a
# disk on a SAS bus needs a non-zero wwn, or RHEL 5.11's installer sees none.
_SCSI_BUS_TYPES = {"qlogic-isp2200": "fc-loop", "mptsas1064": "sas"}


# IDE host adapters: the one channel and drive units the machine claims
# (hw/ia64/sgi-altix330.c takes only the CD at primary-master unit 0).
_IDE_TARGETS = {"sii680": [0]}


# SCSI channels, so SCSI buses, per host adapter; one where not listed.
_SCSI_CHANNELS = {"isp12160": 2, "mptsas1064": 1}


_DS1742_BYTES = 2048


_DS1742_CLOCK_BYTES = 16


# Each Timekeeper kind's NVRAM and the clock reference record its model
# keeps beside it: the m48t35 window (hw/rtc/m48t35.h's M48T35_SIZE and
# M48T35_CLOCK_REF_BYTES), which an IOC3's own Timekeeper also is, and
# the DS1685 (hw/rtc/ds1685.h's NVRAM and DS1685_CLOCK_REF_BYTES).
_TIMEKEEPER_BYTES = {
    "m48t35-compatible": (0x8000, 16),
    "ds1685": (512, 24),
    "ds1744": (0x8000, 16),
}


# The O2's AT29C040A array and its state record (hw/mips/sgi/o2-rom.c's
# AT29_SIZE and AT29_STATE_SIZE).
_IP32_FLASH_BYTES = 512 * 1024


_IP32_FLASH_STATE_BYTES = 512


# The BASEIO PROM flash part (hw/mips/sgi/baseio-flash.c), on the boards
# that fit one.
_IO_FLASH_BYTES = 0x100000


# hw/nvram/ds1225y.c's default size: the file must be exactly this long.
_JAZZ_NVRAM_BYTES = 0x2000


# QEMU's own NIC prefix (net/net.c qemu_macaddr_default_if_unset); the
# launcher puts the emu-id (at most 4095) after it, so no address is QEMU's
# shared default of 52:54:00:12:34:56.
_JAZZ_EMU_ID_MAC_PREFIX = "52:54:00"


# include/hw/ia64/sgi-shub.h's SGI_SHUB_PROM_FLASH_SIZE: the Altix 350's one
# flash, the 6 MiB firmware plus the 2 MiB of variables below it.
_IA64_FLASH_BYTES = 8 * 1024 * 1024


# include/hw/misc/sgi-bedrock-flash.h's SGI_BEDROCK_FLASH_SIZE.
_EXPANSION_FLASH_BYTES = 16 * 1024 * 1024


_IO_FLASH_BOARD_KINDS = {"BASEIO", "BASEIO_G", "GIGACHANNEL"}


_BOOT_PROM_KINDS = {
    "SN0": "ip27-prom", "SN1": "ip35-prom",
    "IP30": "ip30-prom", "IP32": "ip32-prom", "IA64": "snprom",
    "JAZZ": "arc-prom",
    "IP20": "ip20-prom", "IP12": "ip12-prom",
}


def _scsi_node(topology: dict, board: dict) -> dict:
    """The node an I-brick's adapter belongs to, once a second I-brick makes
    the bus numbering ambiguous."""
    if (board["board_kind"] != "IO7" or "slot_index" not in board or
            sum(b["board_kind"] == "IO7" for b in topology["io_boards"]) < 2):
        return {}
    return {"node": topology["xio_attachments"][board["slot_index"]][
        "node_index"]}


def _shub2(topology: dict) -> bool:
    return any(node["asic_kind"] == "SHUB2" for node in topology["nodes"])


def _scsi_adapters_for(topology: dict,
                       fitted: tuple[int, ...] = (0,)) -> list[dict]:
    """One `scsi-adapters` entry per SCSI host adapter any I/O board carries, in
    the same device order `_compile_io_board`/`_compile_bedrock_pci_function`
    already sort PCI functions into, which is the order a launcher fills them
    in. `bus` follows QEMU's own generic-SCSI
    numbering, one bus per host adapter instantiated. IP32 uses the
    explicitly named onboard AIC controllers' child buses instead.
    """
    if topology["generation"] == "IP32":
        # Target 0 is the controllers' own ID. The last targets are
        # hw/mips/sgi/o2.c's o2_scsi_last_target.
        return [{"type": "scsi", "bus": f"aic{index}.0",
                 "targets": list(range(1, last + 1)),
                 **({"boot-target": 1} if index == 0 else {})}
                for index, last in enumerate((6, 15))]
    if topology["generation"] == "IP20":
        # The WD33C93's bus; the host adapter takes ID 0. The PROM boots an
        # install CD only in 512-byte blocks (docs/system/mips/sgi/ip20.rst).
        return [{"type": "scsi", "bus": "scsi.0", "targets": list(range(1, 8)),
                 "boot-target": 1, "cdrom-block-size": 512}]
    if topology["generation"] == "IP12":
        # The same bus; this PROM also reads a CD only at 512-byte blocks.
        return [{"type": "scsi", "bus": "scsi.0", "targets": list(range(1, 8)),
                 "boot-target": 1, "cdrom-block-size": 512}]
    if topology["generation"] == "IA64":
        # One adapter per fitted riser or base I/O card, one bus per
        # channel; the PROM boots the first channel.
        hosts = topology.get("scsi_hba_nodes",
                             [0] * len(topology["scsi_hbas"]))
        kinds = [kind for kind, host in zip(topology["scsi_hbas"], hosts)
                 if host in fitted]
        scsi = [kind for kind in kinds if kind not in _IDE_TARGETS]
        return [{"type": _SCSI_BUS_TYPES.get(kind, "scsi"),
                 "bus": f"scsi.{position * _SCSI_CHANNELS[kind] + channel}",
                 "targets": list(_SCSI_TARGETS[kind]) if not channel else [],
                 **({"boot-target": 1} if not channel else {})}
                for position, kind in enumerate(scsi)
                for channel in range(_SCSI_CHANNELS[kind])
                ] + [{"type": "ide", "bus": "ide.0",
                      "targets": list(_IDE_TARGETS[kind])}
                     for kind in kinds if kind in _IDE_TARGETS]
    if topology["generation"] == "JAZZ":
        # One adapter on its own bus, and the PROM boots the disk at id 0.
        kind = topology["scsi_hbas"][0]
        return [{"type": "scsi", "bus": "scsi.0",
                 "targets": list(_SCSI_TARGETS[kind]), "boot-target": 0}]
    adapters = []
    for board in topology["io_boards"]:
        for function in board["pci"]:
            kind = _enum(function["kind"])
            targets = _SCSI_TARGETS.get(kind)
            if targets is None:
                continue
            if topology["generation"] == "IP30":
                if len(adapters) not in _IP30_SCSI_TARGETS:
                    raise CompileError(
                        f"IP30 SCSI adapter {len(adapters)} has no listed "
                        "targets")
                targets = _IP30_SCSI_TARGETS[len(adapters)]
            adapters.append({
                "type": _SCSI_BUS_TYPES.get(kind, "scsi"),
                "bus": f"scsi.{len(adapters)}",
                "targets": list(targets),
                **_scsi_node(topology, board),
                # The PROM boots the first disk, which a launcher puts at
                # target 1 (the loop id 1 on a Fibre Channel loop).
                **({"boot-target": 1} if 1 in targets else {}),
            })
    return adapters


# include/hw/mips/sgi/sn-machine.h's SGI_SN1_SERIAL_LINES_PER_NODE.
_SN1_SERIAL_LINES_PER_NODE = 5


def _sn1_serial_line(node_index: int, line: int) -> int:
    """sgi_sn1_serial_line(): the -serial position a node's line occupies."""
    return node_index * _SN1_SERIAL_LINES_PER_NODE + line


def _ia64_l1_nodes(topology: dict, fitted: tuple[int, ...]) -> list[int]:
    """The first fitted node of each module that has an L1: the node whose
    serial line the L1 is."""
    if "l1_modules" not in topology:
        return [0]
    return [on[0] for module in topology["l1_modules"]
            if (on := [n for n in topology["modules"][module]["nodes"]
                       if n in fitted])]


# Each onboard Ethernet a board's PCI functions can carry, keyed by the
# catalogue's spelling of the function kind (`_enum`): the network kind,
# the device type a `-net nic` binds by model= (QEMU's
# qemu_configure_nic_device(), which also binds a `-net nic` naming no
# model), and IRIX's interface prefix. An IOC3 fits a MAC only where its
# compiled `ethernet` bit says so; a BaseIO-G MediaIO daughtercard's
# second IOC3 does not.
_ONBOARD_ETHERNETS = {
    "ioc3": ("ioc3-ethernet", "sgi-ioc3-eth", "ef"),
    "bcm5701": ("bcm5701-ethernet", "bcm570x", "tg"),
}


# The board station address QEMU gives an onboard Ethernet when mac= is
# not set and the serial is 0 (include/hw/mips/sgi/sgi-board-identity.h:
# 08:00:69:E, the QEMU kind 1, then the serial and a node or port number).
_BOARD_DEFAULT_MAC = 0x080069E10000


# The address prefix the IP53 PROM's BCM5701 driver accepts: the PROM
# rejects an address outside 08:00:69 and then can't open the interface.
# The PROM enforces this, not QEMU.
_REQUIRED_PREFIX = {"bcm5701": "08:00:69"}


def _mac_text(value: int) -> str:
    return ":".join(f"{(value >> shift) & 0xff:02x}"
                    for shift in range(40, -8, -8))


def _networks_for(topology: dict,
                  fitted: tuple[int, ...] = (0,)) -> list[dict]:
    """Every onboard Ethernet the topology's I/O boards carry, in the order
    QEMU builds them, which is the order its `-net nic` options bind in.
    Each takes the machine's `mac` property plus the number of onboard
    Ethernets before it as its station address (hw/mips/sgi/sn-machine.c's
    sgi_machine_onboard_mac(), which counts an I-brick's IO7 too), so one
    identity address serves them all and no two collide, except an IOC3 on
    a board whose module L1 gives it no address, which keeps whatever its
    `-net nic` names. The first is the default a single-NIC launch wires;
    the others may be left without a backend.
    """
    if topology["generation"] == "IP32":
        # The adapter takes the machine's address, which its identity chip
        # holds, and the machine refuses a -nic mac= that differs.
        return [{"kind": "mace-ethernet",
                 "nic-model": "sgi-mace-eth", "nic-mac-option": "macaddr",
                 "index": 0, "interface": "ec0", "default": True,
                 "required": False,
                 "mac": {"derived": True, "machine-property": "mac",
                         "offset": 0,
                         "default-address": _mac_text(_BOARD_DEFAULT_MAC)}}]
    if topology["generation"] in ("IP20", "IP12"):
        # The Seeq 8003 behind the HPC1; its address is the machine's mac,
        # which the machine also writes to the EEPROM the PROM reads it from.
        return [{"kind": "seeq8003-ethernet",
                 "nic-model": "seeq8003", "nic-mac-option": "macaddr",
                 "index": 0, "interface": "ec0", "default": True,
                 "required": False,
                 "mac": {"derived": True, "machine-property": "mac",
                         "offset": 0,
                         "default-address": _mac_text(_BOARD_DEFAULT_MAC)}}]
    if topology["generation"] == "IA64":
        # No source gives an Altix station address, so the shared identity
        # rule's default stands in (approximated); each riser takes the next.
        return [{"kind": "bcm5701-ethernet",
                 "nic-model": "bcm570x", "nic-mac-option": "macaddr",
                 "index": offset, "interface": f"eth{offset}",
                 "default": not offset, "required": False,
                 "mac": {"derived": True, "machine-property": "mac",
                         "offset": offset,
                         "default-address": _mac_text(
                             _BOARD_DEFAULT_MAC + offset),
                         "default-provenance": "approximated"}}
                for offset, _host in enumerate(
                    host for host in topology.get("nic_nodes", [0])
                    if host in fitted)]
    if topology["generation"] == "JAZZ":
        # No identity chip or property: the launcher makes the address from
        # an emu-id and names it on the NIC. No interface name either.
        return [{"kind": "dp83932-ethernet",
                 "nic-model": "dp83932", "nic-mac-option": "macaddr",
                 "index": 0, "default": True, "required": False,
                 "mac": {"derived": True,
                         "emu-id-prefix": _JAZZ_EMU_ID_MAC_PREFIX}}]
    networks = []
    per_kind: dict[str, int] = {}
    for board in topology["io_boards"]:
        for function in board["pci"]:
            kind = _enum(function["kind"])
            if kind not in _ONBOARD_ETHERNETS:
                continue
            if kind == "ioc3" and not function.get("ethernet"):
                continue
            adapter_kind, nic_model, prefix = _ONBOARD_ETHERNETS[kind]
            offset = len(networks)
            unit = per_kind.get(kind, 0)
            per_kind[kind] = unit + 1
            # A Bedrock board whose IOC3 takes no address from its module
            # L1 (mac-source none) leaves the NIC to its -net nic. An
            # I-brick's IO7 has no such source in the record, but the
            # machine addresses it from its identity, as it does its L1.
            if (board.get("mac_source") == "none" and
                    board.get("board_kind") != "IO7"):
                mac = {"derived": False}
            else:
                mac = {
                    "derived": True,
                    "machine-property": "mac",
                    "offset": offset,
                    "default-address": _mac_text(_BOARD_DEFAULT_MAC + offset),
                }
            if kind in _REQUIRED_PREFIX:
                mac["required-prefix"] = _REQUIRED_PREFIX[kind]
            networks.append({
                "kind": adapter_kind,
                "nic-model": nic_model,
                "nic-mac-option": "macaddr",
                "index": unit,
                "interface": f"{prefix}{unit}",
                "default": not networks,
                "required": False,
                "mac": mac,
            })
    return networks


# The base I/O designs, whose IOC3 carries the board's Timekeeper. An add-in
# card's IOC3 (a Cad Duo in a shoehorn) has none, so it takes no NVRAM.
_TIMEKEEPER_BOARD_KINDS = {
    "IP29_IO", "IP29_IO_CROSSTOWN", "BASEIO", "BASEIO_G", "IO8", "IO9"}


def _timekeeper_board(board: dict) -> bool:
    """Whether a board carries a Timekeeper whose NVRAM persists: a selected
    system Timekeeper or a base I/O design's own IOC3 Timekeeper."""
    return bool(board.get("system_timekeeper")) or (
        board["board_kind"] in _TIMEKEEPER_BOARD_KINDS
        and any(function["kind"] == "IOC3" for function in board["pci"]))


def _timekeeper_initial(board: dict) -> str:
    """What a new machine's NVRAM for this board's Timekeeper starts
    from: the fresh IP27 image an unbacked part installs, unless the
    board's selected system Timekeeper turns that fixture off. An IOC3's
    own Timekeeper keeps the part's default, which installs it."""
    timekeeper = board.get("system_timekeeper")
    if timekeeper and not timekeeper["initial_ip27_fixture"]:
        return "zero"
    return "ip27-nvram"


# A module system controller's configuration NVRAM: eight 256-byte blocks
# at I2C 0x50-0x57 (hw/nvram/sgi-elsc-nvram.h).
_CONTROLLER_NVRAM_BYTES = 2048


def _module_has_controller_nvram(topology: dict, module: dict,
                                 fitted: list[int]) -> bool:
    """Whether a module has a system controller with a configuration
    NVRAM, by the rule `sgi_model_module_has_nvram()` applies: an Origin
    2000-family module controller (MSC), or an Origin 200 Hub whose
    embedded ELSC sits on one of the module's fitted nodes."""
    index = module["controller_index"]
    if index >= 0 and topology["controllers"][index]["kind"] == "MSC":
        return True
    return any((topology["nodes"][node].get("identity") or {}).get(
                   "system_controller", False)
               for node in module["nodes"] if node in fitted)


def _board_node(topology: dict, board: dict) -> int:
    """The node board a PCI-hosted I/O board's host attaches to."""
    host = topology["pci_host_bridges"][board["pci_host_index"]]
    return topology["xio_attachments"][
        host["xio_attachment_index"]]["node_index"]


# The InfiniteReality pipe's flash EEPROM (include/hw/misc/sgi-kona-flash.h).
_KONA_FLASH_BYTES = 0x80000


# The Indigo's HPC1 serial EEPROM: 128 words of 16 bits (docs/system/mips/sgi/
# hardware/hpc1.rst).
_IP20_EEPROM_BYTES = 256


def _bedrock_flash_bytes(model: dict) -> int:
    """A Bedrock node's flash: the PROM window and the second selection of
    the same size the firmware record gives."""
    second = model["machine"]["emulation"]["firmware_payload"][
        "second_selection"]
    return 2 * int(second["size"], 0)


def _stores_for(topology: dict, model: dict,
                fitted: list[int]) -> list[dict]:
    """Every writable persistent store a launch fitting the `fitted` node
    boards has, numbered as the machine numbers what it builds, in the
    order a launcher creates them: each node's boot flash, each BASEIO
    PROM flash, each Timekeeper NVRAM with its clock record, each IO9
    DS1742 with its clock record, then each module system controller's
    configuration NVRAM, then each InfiniteReality slot's flash. The
    name is the file name, the block node name and the machine property
    a launcher binds the store through. `initial` names what a new
    machine's store starts from: an `init-inputs` image, the fresh IP27
    Timekeeper image or zeroes.
    """
    generation = topology["generation"]
    if generation in ("IP20", "IP12"):
        # The PROM is EPROM, bound by -bios, so only the EEPROM is a store.
        return [{"name": "nvram0", "size": _IP20_EEPROM_BYTES,
                 "read-only": False, "initial": "zero"}]
    if generation == "IA64":
        # The SHub 2 flash layout is unread: the PROM comes from -bios only.
        if _shub2(topology):
            return []
        return [{"name": f"node{position}-flash", "size": _IA64_FLASH_BYTES,
                 "read-only": False, "initial": "boot-prom"}
                for position in range(len(fitted))]
    if generation == "JAZZ":
        # The ds1225y has no block node: it takes a file name as a global.
        return [{"name": "nvram0", "size": _JAZZ_NVRAM_BYTES,
                 "read-only": False, "initial": "zero",
                 "bind": {"kind": "global", "device": "ds1225y",
                          "property": "filename", "form": "plain"}}]
    if generation == "IP32":
        # The O2's boot flash is an AT29C040A array and its state record
        # (include/hw/mips/sgi/o2-rom.h), then the DS1685's RAM and clock
        # record. Both flash files start as the PROM and a zeroed record.
        return [
            {"name": "node0-flash", "size": _IP32_FLASH_BYTES,
             "read-only": False, "initial": "boot-prom"},
            {"name": "node0-flash-state", "size": _IP32_FLASH_STATE_BYTES,
             "read-only": False, "initial": "zero"},
            {"name": "nvram0", "size": _TIMEKEEPER_BYTES["ds1685"][0],
             "read-only": False, "initial": "zero"},
            {"name": "nvram0-clock", "size": _TIMEKEEPER_BYTES["ds1685"][1],
             "read-only": False, "initial": "zero"},
        ]
    storage = []
    for position, node in enumerate(fitted):
        if generation == "SN1":
            size = _bedrock_flash_bytes(model)
        else:
            size = topology["nodes"][node]["flash"]["size"]
        storage.append({"name": f"node{position}-flash", "size": size,
                        "read-only": False, "initial": "boot-prom"})
    # A population row keeps every I/O board: QEMU refuses a row that
    # would leave one without the node board it attaches to.
    boards = topology["io_boards"]
    flash_boards = [board for board in boards
                    if board["board_kind"] in _IO_FLASH_BOARD_KINDS]
    for index, _ in enumerate(flash_boards):
        storage.append({"name": f"io{index}-flash", "size": _IO_FLASH_BYTES,
                        "read-only": False, "initial": "io-prom"})
    nvram_sizes = [
        (*_TIMEKEEPER_BYTES[board.get("system_timekeeper", {}).get(
            "kind", "m48t35-compatible")], _timekeeper_initial(board))
        for board in boards if _timekeeper_board(board)]
    for index, (size, clock_size, initial) in enumerate(nvram_sizes):
        storage.append({"name": f"nvram{index}", "size": size,
                        "read-only": False, "initial": initial})
        storage.append({"name": f"nvram{index}-clock", "size": clock_size,
                        "read-only": False, "initial": "zero"})
    # An IO9 board's DS1742 keeps its 2 KiB image and a clock record beside
    # it, as a Timekeeper does, named for the board that owns it
    # (hw/rtc/ds1742.c). A fresh, zeroed image takes the time of day.
    for board in boards:
        if (board.get("ds1742") is not True or
                _board_node(topology, board) not in fitted):
            continue
        storage.append({"name": f"ds1742-{board['id']}-data",
                        "size": _DS1742_BYTES, "read-only": False,
                        "initial": "zero"})
        storage.append({"name": f"ds1742-{board['id']}-clock",
                        "size": _DS1742_CLOCK_BYTES, "read-only": False,
                        "initial": "zero"})
    # An Origin 300 PCI expansion module's configuration storage, the
    # 16 MiB two-position Bedrock flash its experiment selects, named for
    # the module. A new machine's starts blank, as every caller-supplied
    # image has.
    for assembly in topology.get("io_assemblies", ()):
        if assembly.get("configuration_storage"):
            module = topology["modules"][assembly["module_index"]]
            storage.append({"name": f"{module['id']}-flash",
                            "size": _EXPANSION_FLASH_BYTES,
                            "read-only": False, "initial": "zero"})
    modules = [module for module in topology["modules"]
               if _module_has_controller_nvram(topology, module, fitted)]
    for index, _ in enumerate(modules):
        storage.append({"name": f"module{index}-nvram",
                        "size": _CONTROLLER_NVRAM_BYTES,
                        "read-only": False, "initial": "controller-nvram"})
    # Each graphics slot that takes an InfiniteReality pipe keeps that
    # pipe's flash EEPROM, named for the slot, so a combination ircombine
    # stores outlasts the process as it outlasts power-off on a pipe.
    for slot in (topology.get("graphics") or {}).get("slots", []):
        if any(family["family"] == "kona" for family in slot["families"]):
            storage.append({"name": f"{slot['name']}-kona-flash",
                            "size": _KONA_FLASH_BYTES,
                            "read-only": False, "initial": "kona-flash"})
    return storage


def _processor_choices(topology: dict) -> list[dict]:
    """Every processor a launch of @topology may select, the default first,
    each with the per-node memory totals and processor counts it allows.
    A topology with no processor options offers only its nodes' own part.
    """
    if "processor_options" in topology:
        return [{**option, "default": index == 0}
                for index, option in enumerate(topology["processor_options"])]
    node = topology["nodes"][0]
    return [{"assembly": node["cpu_slots"][0]["assembly"],
             "accepted_memory_mib": node["accepted_memory_mib"],
             "cpus_per_node": None, "default": True}]


def _l2_link_lines(topology: dict, nodes: tuple[int, ...],
                   line) -> list[dict]:
    """The link from each C-brick L1 to a rack L2, one per L1, bound by
    the machine's controller-l2-chardev list: the L1 of a controller that
    no module owns and exactly one of @nodes names (a module-owned L1
    serves several boards and takes no link; for the Origin 3900 that
    rests on the topology data, not on a manual). Only C-brick L1s are
    listed; the expansion bricks' L1s also reach the L2 but have no line.

    The owner's guides make an L2 included with every tall rack that
    holds C-bricks, optional in a short rack, and required whenever the
    rack has an R-brick (007-4311-002 p. 42; 007-4240-002 p. 6, 15, 75,
    82-83; 007-4264-002 p. 24, 26, 96; 007-4653-001 p. 116 for the Origin
    3900)."""
    lines = []
    for index, controller in enumerate(topology["controllers"]):
        if controller["kind"] != "L1" or controller.get("owner") == "module":
            continue
        owned = [node for node in
                 topology["modules"][controller["module_index"]]["nodes"]
                 if node in nodes]
        if len(owned) != 1:
            continue
        node = owned[0]
        found = line(
            "l2-link" if node == 0 else f"l2-link-node{node}",
            "l2" if node == 0 else f"l2_node{node}", "l2-link", node=node,
            prop=f"controller-l2-chardev.{len(lines)}")
        found["controller"] = index
        found["setting"] = "l2-controller"
        lines.append(found)
    return lines


# The C-brick firmware image, which also runs the I-brick, and the board
# properties that are not identity entries (hardware/l1-board.rst).
_L1_FIRMWARE_PACKAGE = 0


_L1_BOARD = {"cbrick": {"brick-type": "cbrick", "board-peers": "on"},
             "ibrick": {"brick-type": "ibrick", "board-peers": "on"}}


# The system serial each firmware keeps (hardware/l1-board.rst): the brick's
# letter (I-brick L to R, as its runs showed), a digit 0 to 3, six digits.
_L1_SERIAL_PATTERN = {
    "cbrick": "L(?!0{7}$)(?!3999999$)[0-3][0-9]{6}",
    "ibrick": "[L-R](?!0{7}$)(?!3999999$)[0-3][0-9]{6}",
}


def _l1_location(topology: dict, controller: dict) -> dict:
    """The rack and slot the behavioural L1 reports: the module's rack,
    else rack 1, and its initial module number as the slot."""
    module = topology["modules"][controller["module_index"]]
    return {"rack": module.get("rack", 1),
            "slot": module["initial_module_number"]}


# The boards the machine counts as an onboard Ethernet (sn-machine.c).
_ONBOARD_ETHERNET_KINDS = {"IP29_IO", "IP29_IO_CROSSTOWN", "BASEIO",
                           "BASEIO_G", "IO7"}


def _l1_nic_index(topology: dict, controller: dict) -> int:
    """How many onboard Ethernets the machine numbers before the IO7 of
    this I-brick's module: the offset to its station address."""
    count = 0
    for board in topology["io_boards"]:
        if (board["module_index"] == controller["module_index"]
                and board["board_kind"] == "IO7"):
            return count
        if (board["board_kind"] in _ONBOARD_ETHERNET_KINDS
                and board.get("populated", True)):
            count += 1
    raise CompileError(f"I-brick L1 '{controller['id']}' has no IO7")


def _l1_ibrick_host(topology: dict, controller: dict, owner: dict):
    """The one C-brick controller whose node the I-brick's crossbar is
    cabled to, or None when the XIO cables give it none or several."""
    crossbars = {index for index, crossbar in enumerate(topology["crossbars"])
                 if crossbar["module_index"] == controller["module_index"]}
    hosts = set()
    for cable in topology.get("xio_cables", []):
        kinds = {_enum(end["kind"]): end["index"] for end in cable["ends"]}
        if "node" in kinds and kinds.get("crossbar") in crossbars:
            hosts.add(owner.get(kinds["node"]))
    return hosts.pop() if len(hosts) == 1 and None not in hosts else None


# The module code the C-brick firmware reads for a part, inferred from clock
# and cache alone: which retail part wore a duplicate code is not known.
_PIMM_PSC = {("R12000", 400, 8): 2, ("R14000", 500, 8): 1,
             ("R14000", 600, 8): 3, ("R16000", 800, 8): 5}


def _l1_module_code(assembly: dict) -> int | None:
    return _PIMM_PSC.get((assembly["kind"], assembly["clock_hz"] // 10**6,
                          assembly["cache_mib"]))


def _l1_firmware_lines(topology: dict, nodes: tuple[int, ...], line,
                       lines: list[dict]) -> list[dict]:
    """A board line, a node link and a signal link for each C-brick L1
    whose model entry names a node board, where the machine takes one;
    a board line and a cable to its host for each I-brick L1 with one host;
    and a cable per pair of C-bricks."""
    if (topology["routers"] or topology.get("l1_management")
            or topology.get("io_assemblies") or topology.get("ip53_runtime")
            or any(c["kind"] == "L1" and (
                c.get("owner") == "module" or
                "partition" in c.get("l1", {}))
                for c in topology["controllers"])):
        return []
    found = {}
    for index, controller in enumerate(topology["controllers"]):
        if (controller["kind"] != "L1"
                or controller.get("l1", {}).get("profile") != "cbrick"):
            continue
        owned = [node for node in
                 topology["modules"][controller["module_index"]]["nodes"]
                 if node in nodes]
        if len(owned) == 1:
            found[index] = owned[0]
    stated = [i for i in found
              if topology["controllers"][i]["l1"].get("node_board")]
    if stated and len(stated) != len(found):
        raise CompileError(
            f"'{topology['name']}': a node board is stated for only some "
            "C-brick L1s, which a firmware L1 needs for all")
    if not stated:
        return []

    def board_line(name, index, node, brick, extra):
        found_line = line(name, "", "l1-board", node=node)
        found_line.update({
            "controller": index, "setting": "l1-controller",
            "firmware-package": _L1_FIRMWARE_PACKAGE,
            "board": {**_L1_BOARD[brick],
                      **_l1_location(topology, topology["controllers"][index]),
                      **extra},
            "system-serial-pattern": _L1_SERIAL_PATTERN[brick]})
        if brick == "ibrick":
            found_line["station-address"] = True
        return found_line

    links = []
    for count, (index, node) in enumerate(found.items()):
        suffix = "" if node == 0 else f"-node{node}"
        under = suffix.replace("-", "_")
        board = topology["controllers"][index]["l1"]["node_board"]
        # Each C-brick's own serial: the PROM names a hub by it.
        links.append(board_line(
            f"l1-board{suffix}", index, node, "cbrick",
            {"node-board-name": board["name"], "identity-index": node}))
        for kind, key in (("l1-node-link", "node"), ("l1-signals", "signal")):
            link = line(f"{kind}{suffix}", f"{kind.replace('-', '_')}{under}",
                        kind, node=node,
                        prop=f"controller-l1-{key}-chardev.{count}")
            link["controller"] = index
            link["setting"] = "l1-controller"
            if kind == "l1-node-link":
                link["transport"] = 0
            links.append(link)
        console = next(item for item in lines
                       if item["node"] == node and item["name"] in
                       ("l1", f"l1-node{node}"))
        console["controller"] = index
        console["setting"] = "l1-controller"
    owner = {node: index for index, node in found.items()}
    for peer in topology.get("l1_peer_links", []):
        first, second = (peer["source_controller_index"],
                         peer["target_controller_index"])
        if first < second and first in found and second in found:
            cable = line(f"l1-cable-{first}-{second}",
                         f"l1_cable_{first}_{second}", "l1-cable",
                         node=found[first])
            cable.update({"controller": first, "channel": 0,
                          "peer": second, "peer-channel": 0,
                          "setting": "l1-controller"})
            links.append(cable)
    ibricks = sum(1 for c in topology["controllers"]
                  if c["kind"] == "L1"
                  and c.get("l1", {}).get("profile") == "ibrick")
    for index, controller in enumerate(topology["controllers"]):
        if (controller["kind"] != "L1"
                or controller.get("l1", {}).get("profile") != "ibrick"):
            continue
        host = _l1_ibrick_host(topology, controller, owner)
        if host is None:
            continue
        number = controller["module_index"]
        # The machine's behavioural I-brick L1s take their module index once
        # there are several, and 0 for a single one.
        nic = _l1_nic_index(topology, controller)
        links.append(board_line(
            f"l1-board-ibrick{number}", index, found[host], "ibrick",
            {**({"identity-index": number} if ibricks > 1 else {}),
             **({"nic-index": nic} if nic else {})}))
        cable = line(f"l1-cable-{host}-{index}",
                     f"l1_cable_{host}_{index}", "l1-cable",
                     node=found[host])
        cable.update({"controller": host, "channel": 1, "peer": index,
                      "peer-channel": 0, "setting": "l1-controller"})
        links.append(cable)
        console = line(f"l1-ibrick{number}", f"l1_ibrick{number}", "console",
                       node=found[host])
        console.update({"controller": index, "setting": "l1-controller"})
        links.append(console)
    return links


def _serial_lines_for(topology: dict, machine: str,
                      nodes: tuple[int, ...]) -> list[dict]:
    """Every serial line the machine reads, with its -serial position: the
    console, the system controller's, the second IOC3 port (one a Wacom
    tablet can drive, on some), and the lines the machine's transmit
    records come out on. The Origin 3000 C-brick L1s' links to a rack L2
    follow, bound by property rather than by position."""
    generation = topology["generation"]

    def line(name, chardev, kind, node=0, serial=None, prop=None):
        return {"name": name, "chardev": chardev, "kind": kind,
                "node": node,
                **({"serial": serial} if serial is not None else {}),
                **({"property": prop} if prop is not None else {})}

    if generation == "IA64":
        return [line("l1", "l1", "console", serial=0)] + [
            line(f"l1-node{node}", f"l1_node{node}", "system-controller",
                 node=node, serial=position)
            for position, node in enumerate(
                _ia64_l1_nodes(topology, nodes)[1:], 1)]
    if generation == "JAZZ":
        return [line("jazz-a", "jazz_a", "console", serial=0),
                line("jazz-b", "jazz_b", "second-port", serial=1)]
    if generation in ("IP20", "IP12"):
        return [line("serial-1", "serial_1", "console", serial=0),
                line("serial-2", "serial_2", "second-port", serial=1)]
    if generation == "IP32":
        return [line("mace-a", "mace_a", "console", serial=0),
                line("mace-b", "mace_b", "second-port", serial=1)]
    if generation == "IP30":
        return [line("ioc3-a", "ioc3_a", "console", serial=0),
                line("ioc3-b", "ioc3_b", "second-port", serial=1),
                line("ioc3-a-record", "ioc3_a_record", "record", serial=2),
                line("ioc3-b-record", "ioc3_b_record", "record", serial=3)]
    if "ip53_runtime" in topology:
        return [line("l1", "l1", "console", serial=0)] + [
            line(f"ioc4-serial-{port}", f"ioc4_serial_{port}", "second-port",
                 serial=port + 1) for port in range(4)]
    b_kind = "tablet" if machine in TABLET else "second-port"
    if generation == "SN1":
        lines = [line("l1", "l1", "console", serial=0),
                 line("ioc3-a", "ioc3_a", "second-port", serial=1),
                 line("ioc3-b", "ioc3_b", b_kind, serial=2),
                 line("ioc3-a-record", "ioc3_a_record", "record", serial=3),
                 line("ioc3-b-record", "ioc3_b_record", "record", serial=4)]
        for controller in topology["controllers"]:
            owned = topology["modules"][controller["module_index"]]["nodes"]
            if controller["kind"] == "L1" and owned and owned[0]:
                node = owned[0]
                lines.append(line(f"l1-node{node}", f"l1_node{node}",
                                  "system-controller", node=node,
                                  serial=_sn1_serial_line(node, 0)))
        # An I-brick's onboard IOC3 on a later node: its serial port A
        # and that port's transmit record, as the builder places them.
        for board in topology["io_boards"]:
            if board["board_kind"] != "IO7" or "slot_index" not in board:
                continue
            node = topology["xio_attachments"][
                board["slot_index"]]["node_index"]
            if node and node in nodes:
                lines.append(line(f"ioc3-a-node{node}", f"ioc3_a_node{node}",
                                  "second-port", node=node,
                                  serial=_sn1_serial_line(node, 1)))
                lines.append(line(f"ioc3-a-node{node}-record",
                                  f"ioc3_a_node{node}_record", "record",
                                  node=node,
                                  serial=_sn1_serial_line(node, 3)))
        if machine == "origin3000":
            lines += _l2_link_lines(topology, nodes, line)
            lines += _l1_firmware_lines(topology, nodes, line, lines)
        return lines
    # SN0: node n's block starts at 6n (IOC3 A and B, the system
    # controller's AUX, the bring-up UART, the two records).
    lines = [line("ioc3-a", "ioc3_a", "console", serial=0),
             line("ioc3-b", "ioc3_b", b_kind, serial=1),
             line("elsc", "elsc", "system-controller", serial=2)]
    if topology["junk_uart"] != -1:
        lines.append(line("bringup", "bringup", "bring-up",
                          node=topology["junk_uart"], serial=3))
    lines += [line("ioc3-a-record", "ioc3_a_record", "record", serial=4),
              line("ioc3-b-record", "ioc3_b_record", "record", serial=5)]
    for module in topology["modules"][1:]:
        if module["nodes"]:
            node = module["nodes"][0]
            lines.append(line(f"elsc-node{node}", f"elsc_node{node}",
                              "system-controller", node=node,
                              serial=6 * node + 2))
    if machine in ("origin2000", "onyx2"):
        # The BaseIO-G's MediaIO ports, bound by the card's own properties.
        lines += [line("mio-a", "mio_a", "media-io",
                       prop="sgi-xio-baseio.mio-chardev-a"),
                  line("mio-b", "mio_b", "media-io",
                       prop="sgi-xio-baseio.mio-chardev-b"),
                  line("mio-parallel", "mio_parallel", "media-io",
                       prop="parallel")]
    return lines


_BOARD_PRODUCTS = [
    ("menet", "the MENET XIO card, a BaseIO-family board", "sgi-xio-baseio",
     [("preset", "menet")]),
    ("mscsi", "the MSCSI XIO card, a BaseIO-family board", "sgi-xio-baseio",
     [("preset", "mscsi")]),
    ("pci-carrier", "a PCI carrier on an XIO slot", "sgi-pci-carrier", []),
    ("pci-shoehorn", "a PCI shoehorn carrying a Cad Duo in PCI slot 1",
     "sgi-pci-shoehorn", [("cad-duo-slot", "1")]),
    ("pci-expansion", "a PCI expansion board", "sgi-pci-expansion", []),
]


# The Octane's PCI shoehorn as Octane inventories print it; a photographed
# label says -002 revision B.
_IP30_PCI_SHOEHORN = ("pci-shoehorn", "a PCI shoehorn with its one PCI slot "
                      "empty", "sgi-pci-shoehorn",
                      [("board-part", "030-1275-004"),
                       ("board-revision", "A"),
                       ("flash-empty-reads-high", "true"),
                       ("first-slot", "1"), ("slots", "1")])


_IP30_PCI_CAGE = ("pci-cage", "the Octane PCI module, three PCI slots",
                  "sgi-octane-pci-cage", [])


# The PCI module's Crossbow port, beside the XIO slots at 9 to 12.
_IP30_PCI_MODULE_SLOT = "widget-13"


def _by_slot_name(name: str) -> list[dict]:
    return [{"name": "slot", "value": name}]


def _ip30_board_slots(result: dict) -> list[dict]:
    """The Octane's slots for a board other than a graphics pipe: a PCI
    shoehorn in each of the XIO slots a pipe can take, and the PCI module
    in the port of its own."""
    def slot(name, description, product):
        key, text, device, props = product
        return {
            "name": name, "description": description,
            "placement": _by_slot_name(name),
            "products": [{
                "product": key, "description": text, "kind": "device",
                "device": device,
                "properties": [{"name": prop, "value": value}
                               for prop, value in props],
            }]}

    names = sorted((item["name"] for item in result["graphics"]["slots"]),
                   key=lambda name: int(name.rpartition("-")[2]))
    return [slot(name, "an XIO slot", _IP30_PCI_SHOEHORN)
            for name in names] + [
        slot(_IP30_PCI_MODULE_SLOT, "the PCI module's Crossbow port",
             _IP30_PCI_CAGE)]


# The O2's one PCI option slot is device 3 on the MACE bus; the one product
# is the card the model has been run with, not a limit on what PCI accepts.
_IP32_PCI_OPTION_SLOT = {
    "name": "pci",
    "description": "the O2's PCI option slot, PCI device 3",
    "placement": [{"name": "bus", "value": "mace.0"},
                  {"name": "addr", "value": "3"}],
    "products": [{
        "product": "lsi53c810", "kind": "device", "device": "lsi53c810",
        "description": "an LSI 53C810 PCI SCSI card", "properties": []}],
}


# The adapter sits on GBE's flat-panel I2C bus, not in a PCI or XIO slot.
_IP32_FLATPANEL_SLOT = {
    "name": "flatpanel",
    "description": "the O2's flat-panel connector, on GBE's flat-panel "
                   "I2C bus",
    "placement": [{"name": "bus", "value": "i2cfp"}],
    "products": [{
        "product": "1600sw-flat-panel-adapter", "kind": "device",
        "device": "sgi-o2-1600sw-flat-panel-adapter",
        "description": "the 1600SW flat-panel adapter board",
        "properties": []}],
}


def _board_slots_for(result: dict, usable: set[int]) -> list[dict]:
    """The slots of one rendered topology that take a board other than a
    graphics pipe: the BaseIO slot, whose card QEMU builds before any
    -device exists and so a launch picks with a machine property, and those
    empty XIO slots a node count makes @usable, which take each XIO card."""
    if result["generation"] == "ip30":
        return _ip30_board_slots(result)
    if result["generation"] == "ip32":
        return [_IP32_PCI_OPTION_SLOT, _IP32_FLATPANEL_SLOT]
    slots = []
    for board in result["io-boards"]:
        preset = board.get("preset")
        if board.get("label") != "io1" or preset not in ("io6", "io6g"):
            continue
        products = ["io6", "io6g"] if preset == "io6" else ["io6g"]
        slots.append({
            "name": "io1",
            "description": "the BaseIO slot, which holds the machine's "
                           "own base I/O board",
            "default": preset,
            "products": [{
                "product": name,
                "description": ("the plain BaseIO" if name == "io6" else
                                "the BaseIO-G, with a second MediaIO IOC3 "
                                "and four PS/2 ports"),
                "kind": "machine-property",
                # With one card to fit there is no property to pick it by.
                "properties": [{"name": "baseio-preset", "value": name}]
                              if len(products) > 1 else [],
            } for name in products]})
    for index, xio in enumerate(result["xio-slots"]):
        if index not in usable:
            continue
        slots.append({
            "name": xio["label"],
            "description": "an empty XIO slot",
            "placement": _by_slot_name(xio["label"]),
            "products": [{
                "product": name, "description": text, "kind": "device",
                "device": device,
                "properties": [{"name": key, "value": value}
                               for key, value in props],
            } for name, text, device, props in _BOARD_PRODUCTS]})
    return slots


def _processor_id(assembly: dict) -> str:
    """The assembly's own id, or one made from its part, clock and cache
    where the model file names only the socket it sits in."""
    if assembly["id"] != "cpu0":
        return assembly["id"]
    return (f"{assembly['kind'].lower()}-{assembly['clock_hz'] // 10**6}mhz-"
            f"{assembly['cache_mib']}mb")


def _cpu_type(assembly: dict) -> str:
    return (assembly["id"] if assembly["kind"] == "MADISON"
            else assembly["kind"])


def _by_node_count(rows: list[dict], items_for, key) -> list[dict]:
    """The items of the largest of @rows, each one a smaller row lacks
    with the smallest node count it appears at."""
    fewest = min(len(row["nodes"]) for row in rows)
    merged: dict = {}
    order: list = []
    for row in rows:
        items = {key(item): item for item in items_for(tuple(row["nodes"]))}
        order = order or list(items)
        for name, item in items.items():
            found = merged.setdefault(name, {"item": item, "counts": set()})
            if found["item"] != item:
                raise CompileError(f"'{name}' differs by node count")
            found["counts"].add(len(row["nodes"]))
    counts = {len(row["nodes"]) for row in rows}
    result = []
    for name in order:
        least = min(merged[name]["counts"])
        if merged[name]["counts"] != {n for n in counts if n >= least}:
            raise CompileError(f"'{name}' is not kept by a larger machine")
        result.append({**merged[name]["item"],
                       **({"min-nodes": least} if least > fewest else {})})
    if len(result) != len(merged):
        raise CompileError("a smaller machine has an item the largest lacks")
    return result


def _firmware_for(topology: dict, stores: list[dict]) -> list[dict]:
    firmware = [{"name": "boot-prom",
                 "kind": _BOOT_PROM_KINDS[topology["generation"]],
                 "required": True,
                 "size": topology["nodes"][0]["flash"]["size"],
                 **({"property": "rom-image"}
                    if topology["generation"] == "IP32" else {})}]
    if any(store["initial"] == "io-prom" for store in stores):
        firmware.append({"name": "io-prom", "kind": "io6-prom",
                         "required": True, "property": "io-prom"})
    return firmware


def _processors_for(topology: dict, machine: str, default_memory: int,
                    populations: list[list[int]],
                    firmware_l1: bool) -> list[dict]:
    processors = []
    for choice in _processor_choices(topology):
        assembly = choice["assembly"]
        allowed = choice["cpus_per_node"]
        accepted = [row for row in populations
                    if allowed is None or set(row) <= set(allowed)]
        code = _l1_module_code(assembly) if firmware_l1 else None
        properties = processor_properties(machine, topology, choice)
        processors.append({
            "id": _processor_id(assembly), "default": choice["default"],
            "cpu-type": _cpu_type(assembly),
            "clock-hz": assembly["clock_hz"],
            "cache-mib": assembly["cache_mib"],
            **({"prid": assembly["prid"]}
               if assembly.get("prid") is not None else {}),
            **({"l1-module-code": code} if code is not None else {}),
            **({"populations": accepted} if accepted != populations else {}),
            "memory": {"accepted-mib": list(choice["accepted_memory_mib"]),
                       "default-mib": default_memory},
            **({"properties": properties} if properties else {}),
        })
    return processors


def describe_topology(model: dict, topology: dict, build: dict) -> dict:
    """The public record of one compiled @topology; @build is its rendered
    build record. A population row graded unknown is left out: QEMU
    refuses it."""
    machine = model["machine"]["emulation"]["machine_name"]
    population = model["composition"]["population"]
    memory = set(population["memory_mib_per_node"])
    dimms = set(population["dimms_per_node"])
    if len(memory) != 1 or len(dimms) != 1:
        raise CompileError(
            f"'{topology['name']}' needs one default memory size for every "
            f"node, not {sorted(memory)} MiB in {sorted(dimms)} DIMMs")
    rows = sorted((row for row in topology["node_populations"]
                   if row["grade"] != "UNKNOWN"),
                  key=lambda row: -len(row["nodes"]))
    populations = [list(cpus) for row in rows
                   for cpus in row["supported_cpu_populations"]]
    stores = _by_node_count(
        rows, lambda nodes: _stores_for(topology, model, list(nodes)),
        lambda item: item["name"])
    lines = _by_node_count(
        rows, lambda nodes: _serial_lines_for(topology, machine, nodes),
        lambda item: item["name"])
    properties, groups = topology_properties(
        machine, topology, min(dimms), len(rows[0]["nodes"]),
        sum(populations[0]), lines)
    usable = {tuple(row["nodes"]): {item["slot"] for item in row["xio_slots"]}
              for row in rows}
    slots = _by_node_count(
        rows, lambda nodes: _board_slots_for(build, usable[nodes]),
        lambda item: item["name"])
    return {
        "name": topology["name"],
        "description": topology["description"],
        "populations": populations,
        "processors": _processors_for(
            topology, machine, min(memory), populations,
            any(line["kind"] == "l1-board" for line in lines)),
        "dimms-per-node": min(dimms),
        "stores": stores,
        "firmware": _firmware_for(topology, stores),
        **({"graphics": build["graphics"]} if "graphics" in build else {}),
        **({"board-slots": slots} if slots else {}),
        "scsi-buses": _by_node_count(
            rows, lambda nodes: _scsi_adapters_for(topology, nodes),
            lambda item: item["bus"]),
        "networks": _by_node_count(
            rows, lambda nodes: _networks_for(topology, nodes),
            lambda item: (item["kind"], item["index"])),
        "serial-lines": lines,
        "properties": properties,
        "property-groups": groups,
        **({"audio": AUDIO[machine]} if machine in AUDIO else {}),
        "usb-input": machine in USB_INPUT,
        "hostid-source": HOSTID_SOURCES[machine],
        "clock": clock_record(machine),
    }
