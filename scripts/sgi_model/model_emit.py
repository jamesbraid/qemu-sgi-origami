# SPDX-License-Identifier: BSD-3-Clause

"""Emit the compiled catalogue and its manifest.

Takes the dictionaries `model_compile.compile_model` produces, one per
configuration, and renders `hw/mips/sgi/sgi-machines.json` (`topologies`
trimmed to what the catalogue output rule keeps, plus the
launcher-facing `offerings` list -- see `render_catalogue_json`) and the
manifest `sn-model.json` (`format: 4`, format key `"sgi-sn"`). QEMU parses
the catalogue into QAPI-generated types (`qapi/sgi-machines.json`) at build
time; this module no longer renders C.
"""

from __future__ import annotations

import hashlib
import json
import re

from .model_compile import CompileError, compile_model
from .registry import (
    DEVICES, HOSTID_SOURCES, PLANNED_PRODUCTS, PRIVATE_USER_NETWORK,
    clock_record,
    ip53_runtime_profile,
)
from .settings import SETTING_DEFINITIONS, offering_settings
from .system_model import model_variant


def render_manifest(source_models: dict[str, dict], outputs: dict[str, str]) -> str:
    """The `sn-model.json` manifest: format 4, format key `sgi-sn`."""
    manifest = {
        "format": 4,
        "format_key": "sgi-sn",
        "source_sha256": hashlib.sha256(json.dumps(
            source_models, sort_keys=True, separators=(",", ":"),
        ).encode()).hexdigest(),
        "outputs": {path: hashlib.sha256(text.encode()).hexdigest()
                     for path, text in sorted(outputs.items())},
    }
    return json.dumps(manifest, indent=2, sort_keys=True) + "\n"


def _strip_none(value):
    """Drop every dict key whose value is `None`, recursively.

    `model_compile.compile_model` marks an unpopulated slot or an unknown
    byte size with `None` (a `SGIModelCpuSlot` with no fitted processor, an
    I/O board with no IOC3 function, an identity resource of undocumented
    size). QAPI represents "not present" by the key being absent, not by an
    explicit JSON `null`, so the catalogue must never emit one.
    """
    if isinstance(value, dict):
        return {key: _strip_none(item) for key, item in value.items()
                 if item is not None}
    if isinstance(value, list):
        return [_strip_none(item) for item in value]
    return value


def _enum(value: str) -> str:
    """A compiled `*_KIND`-style tag as the catalogue's lower-case,
    hyphenated form (`AM29F080` -> `am29f080`, `IP29_IO` -> `ip29-io`).
    Every other `kind` field (a processor's, e.g. `"R10000"`) is a plain
    catalogued string, not an enumeration, and keeps its compiled value
    unchanged.
    """
    return value.lower().replace("_", "-")


def _kebab_keys(value):
    """Recursively rename every dict key from the compiler's snake_case to
    the catalogue's QAPI-convention lower-case-hyphenated form, leaving
    every value untouched. Used only for substructures the ownership rule
    does not trim (a module's membership, a CPU population, a processor
    assembly): every record the rule does trim is rendered by its own
    explicit function below instead, so a field the rule drops cannot leak
    back in by this generic path.
    """
    if isinstance(value, dict):
        return {key.replace("_", "-"): _kebab_keys(item) for key, item in value.items()}
    if isinstance(value, list):
        return [_kebab_keys(item) for item in value]
    return value


# the catalogue ownership rule keeps a node's controller-bus identity (its revisions and
# fitted serial) and drops the addresses a datasheet already fixes for
# every Hub: the I2C controller's own bus offset and the ELSC/NVRAM
# addresses behind it (hw/misc/sgi-hub.c and sn0.c already carry those as
# device constants; nothing in the builder reads them off the descriptor).
def _identity(raw: dict) -> dict:
    identity = {
        "serial": raw["serial"],
        "i2c-controller": raw["i2c_controller"],
        "system-controller": raw["system_controller"],
    }
    for source, target in (("ni_revision", "ni-revision"),
                           ("widget_revision", "widget-revision"),
                           ("clock_hz", "clock-hz")):
        if source in raw:
            identity[target] = raw[source]
    return identity


# Flash kind and size only: which named views (reset/lboot/rboot on SN0;
# reset/local/local-high/remote on SN1) a node's flash controller answers,
# and their addresses, are a per-node-ASIC constant (every view the
# compiler ever emitted was already sized to the flash's own total size),
# so sn1-node.c now names them itself instead of reading them here.
def _flash(raw: dict) -> dict:
    flash = {"kind": _enum(raw["kind"]), "size": raw["size"]}
    for wire in ("select", "strap"):
        if wire in raw:
            flash[wire] = raw[wire]
    return flash


def _node(raw: dict) -> dict:
    if raw["asic_kind"] in ("CRIME", "SHUB", "SHUB2", "RC4030", "MC", "PIC1"):
        return {
            "id": raw["id"], "asic-kind": _enum(raw["asic_kind"]),
            # A SHub in a multi-node machine sits in a module.
            **({"module-index": raw["module_index"], "slot": raw["slot"]}
               if "module_index" in raw else {}),
            "cpu-slots": _kebab_keys(raw["cpu_slots"]),
            "bank-mib": raw["bank_mib"],
            "accepted-memory-mib": raw["accepted_memory_mib"],
            "flash": _flash(raw["flash"]), "slave-role": False,
        }
    if raw["asic_kind"] == "HEART":
        return {
            "id": raw["id"], "module-index": raw["module_index"],
            "slot": raw["slot"], "asic-kind": "heart",
            "heart": _kebab_keys(raw["heart"]),
            "cpu-slots": _kebab_keys(raw["cpu_slots"]),
            "bank-mib": raw["bank_mib"],
            "accepted-memory-mib": raw["accepted_memory_mib"],
            "accepted-bank-mib": raw["accepted_bank_mib"],
            "banks-descending": raw["banks_descending"],
            "flash": _flash(raw["flash"]), "slave-role": False,
        }
    node = {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "slot": raw["slot"],
        "hub-slot-bits": raw["hub_slot_bits"],
        "asic-kind": _enum(raw["asic_kind"]),
        "identity": _identity(raw["identity"]),
        "cpu-slots": _kebab_keys(raw["cpu_slots"]),
        "bank-mib": raw["bank_mib"],
        "accepted-memory-mib": raw["accepted_memory_mib"],
        "flash": _flash(raw["flash"]),
        "slave-role": raw["slave_role"],
    }
    if "option_intx_map" in raw:
        node["option-intx-map"] = raw["option_intx_map"].copy()
    if "bedrock" in raw:
        node["bedrock"] = _kebab_keys(raw["bedrock"])
    if raw.get("role") == "memory":
        node["role"] = "memory"
    if raw.get("board_kind") in ("ip53", "ip35", "ip53-cx"):
        node["board-kind"] = raw["board_kind"]
    return node


def _io_peer(raw: dict) -> dict:
    return {
        "id": raw["id"], "module-index": raw["module_index"], "slot": raw["slot"],
        "asic-kind": _enum(raw["asic_kind"]), "identity": _identity(raw["identity"]),
    }



# The compiler checks port count against the selected router family.
def _router(raw: dict) -> dict:
    return {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "slot": raw["slot"],
        "part": raw["part"],
        "revision": raw["revision"],
        "chip-inputs": raw["chip_inputs"],
        "serial": raw["serial"],
        **({"synthetic-diagnostics": True}
           if raw.get("synthetic_diagnostics") else {}),
        **({"node-ports": raw["node_ports"]} if "node_ports" in raw else {}),
        **({"disabled-ports": raw["disabled_ports"]}
           if "disabled_ports" in raw else {}),
        **({"role": raw["role"]} if "role" in raw else {}),
    }


def _link_end(raw: dict) -> dict:
    return {"kind": _enum(raw["kind"]), "index": raw["index"], "port": raw["port"]}


def _cable(raw: dict) -> dict:
    return {
        "name": raw["name"],
        "kind": _enum(raw["kind"]),
        "ends": [_link_end(end) for end in raw["ends"]],
    }


# A Crossbow's or an XBridge crossbar's own manufacturer id, part number
# and initially-populated-links mask are fixed by which chip it is
# (sn-machine.c already hardcodes the wired-link-position mask rather than
# reading one, and computes which links start alive by walking
# xio-attachments, never by reading initially_operational_links); the
# builder keys a part-number table on `kind` instead of reading one here.
def _crossbar(raw: dict) -> dict:
    return {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "kind": _enum(raw["kind"]),
        "widget-revision": raw["widget_revision"],
    }


# The decode mask and discovery widget an attachment names are fixed by
# which chip answers a direct XIO link (IP29's Bridge decodes the
# same widget mask on every Origin 200 built), so a direct attachment
# (crossbar-index -1) carries them as a node-device constant instead.
def _xio_attachment(raw: dict) -> dict:
    return {
        "crossbar-index": raw["crossbar_index"],
        "widget": raw["widget"],
        "node-index": raw["node_index"],
    }


def _xio_cable(raw: dict) -> dict:
    return {
        "name": raw["name"],
        "ends": [{"kind": _enum(end["kind"]), "index": end["index"],
                  **({"port": end["port"]} if "port" in end else {})}
                 for end in raw["ends"]],
    }


def _xio_slot(raw: dict) -> dict:
    return {
        "id": raw["id"],
        "crossbar-index": raw["crossbar_index"],
        "widget": raw["widget"],
        "controlling-node": raw["controlling_node"],
        "label": raw["label"],
    }


# the catalogue ownership rule's own worked example: "a board record carries preset,
# carrier, module, attachment, part, revision and serial". `carrier` is
# derived from `board_kind` alone, the one fact a launcher or the public
# `sgi` command needs to describe where the board sits: fixed to a node
# board, a removable XIO card, or a PCI board the machine places outright.
# `attachment` is the physical slot/head label (`slot_index`); a PCI
# function's own position, interrupt input and IOC3 population flags are
# device facts sgi-baseio's preset table already carries and the compiler
# no longer computes, but the IOC3 function's own one-wire identity is a
# genuine fitted-part fact with no other home, so it survives as
# `ioc3-serial`, absent where this preset's IOC3 head carries no
# population (Origin 300's second XBridge head).
_IO_BOARD_CARRIER = {
    "IP30": "onboard",
    "IP29_IO": "onboard",
    "IP29_IO_CROSSTOWN": "onboard",
    "BASEIO": "xio-slot",
    "BASEIO_G": "xio-slot",
    "IO8": "machine-placed",
    "IO7": "machine-placed",
    "FUEL": "onboard",
    "IO9": "machine-placed",
    "PCI_SHOEHORN": "xio-slot",
    "PCI_CARRIER": "xio-slot",
    "PIC": "machine-placed",
    "GIGACHANNEL": "machine-placed",
    "KONA": "xio-slot",
    "MENET": "xio-slot",
    "MSCSI": "xio-slot",
    "MGRAS": "xio-slot",
    "ODYSSEY": "machine-placed",
    "VBRICK": "machine-placed",
}

# The catalogue's own preset names, distinct from the compiler's internal
# `board_kind` tags: the Origin 2000 family's plain and MediaIO-carrying
# BaseIO boards catalog as `io6` and `io6g`, the names sgi-baseio's own
# preset table (and QEMU's launch-selectable `-M ...,io-board=`) use, not
# the `_enum()`-derived `baseio`/`baseio-g`. Every other board kind's
# preset still matches its `_enum()`-derived form.
_IO_BOARD_PRESET = {
    "IP30": "ip30",
    "IP29_IO": "ip29-io",
    "IP29_IO_CROSSTOWN": "ip29-io-crosstown",
    "BASEIO": "io6",
    "BASEIO_G": "io6g",
    "IO8": "io8",
    "IO7": "io7",
    "FUEL": "fuel",
    "IO9": "io9",
    "PCI_SHOEHORN": "pci-shoehorn",
    "PCI_CARRIER": "pci-carrier",
    "PIC": "pic",
    "GIGACHANNEL": "gigachannel",
    "KONA": "kona",
    "MENET": "menet",
    "MSCSI": "mscsi",
    "MGRAS": "mgras",
    "ODYSSEY": "odyssey",
    "VBRICK": "vbrick",
}

# The base I/O designs, whose IOC3 carries the board's Timekeeper. An add-in
# card's IOC3 (a Cad Duo in a shoehorn) has none, so it takes no NVRAM.
_TIMEKEEPER_BOARD_KINDS = {
    "IP29_IO", "IP29_IO_CROSSTOWN", "BASEIO", "BASEIO_G", "IO8", "IO9"}


def _io_board(raw: dict) -> dict:
    board = {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "preset": _IO_BOARD_PRESET[raw["board_kind"]],
        "carrier": _IO_BOARD_CARRIER[raw["board_kind"]],
        "populated": raw.get("populated", True),
        "other-identity-parts": raw["other_identities"],
    }
    if "slot_index" in raw:
        board["attachment"] = raw["slot_index"]
    if "pci_host_index" in raw:
        board["pci-host-index"] = raw["pci_host_index"]
        board["pci-head"] = raw["pci_head"]
    elif "pci_head" in raw:
        board["pci-head"] = raw["pci_head"]
    if raw.get("label") is not None:
        board["label"] = raw["label"]
    for name, key in (("part", "part"), ("revision", "revision"),
                      ("serial", "serial"), ("ioc3-serial", "ioc3_serial")):
        if raw[key] is not None:
            board[name] = raw[key]
    if "system_timekeeper" in raw:
        board["system-timekeeper"] = _kebab_keys(raw["system_timekeeper"])
    if raw.get("ds1742") is True:
        board["ds1742"] = True
    if raw.get("fibre_channel") is True:
        board["fibre-channel"] = True
    if "ds1742_fresh_year_base" in raw:
        board["ds1742-fresh-year-base"] = raw["ds1742_fresh_year_base"]

    for key in ("ioc3_subsystem_id", "mac_source"):
        if key in raw:
            board[key.replace("_", "-")] = _kebab_keys(raw[key])
    pci_functions = raw.get("pci_functions", [])
    emit_pci_functions = "pci_functions" in raw
    if raw.get("board_kind") == "IO9" or (
            raw.get("board_kind") == "PIC" and raw.get("pci")):
        pci_functions = raw.get("pci", [])
        emit_pci_functions = "pci" in raw
    if emit_pci_functions:
        functions = []
        for entry in pci_functions:
            function = {"kind": _enum(entry["kind"]),
                        "revision": entry["revision"]}
            for key in ("pci_device", "pci_function", "intx_pin",
                        "behind", "head_pin", "pic_input", "clock_hz",
                        "serial_dma_experimental"):
                if key in entry:
                    function[key.replace("_", "-")] = entry[key]
            functions.append(function)
        board["pci-functions"] = functions
    return board


# A shared controller's MicroLAN/NVRAM addresses are fixed by the MSC
# chip and unread by the builder (module-management identity is built
# from the module's own serial and slot, not from these); dropped.
def _controller(raw: dict) -> dict:
    controller = {
        "id": raw["id"],
        "module-index": raw["module_index"],
        "kind": _enum(raw["kind"]),
    }
    if "l1" in raw:
        controller["l1"] = _kebab_keys(raw["l1"])
    if "owner" in raw:
        controller["owner"] = raw["owner"]
    if "profile" in raw:
        controller["profile"] = raw["profile"]
    return controller


def _render_topology(topology: dict, machine_name: str,
                     machine_default: bool = False) -> dict:
    """One `compile_model` entry as the catalogue's `topologies` JSON shape,
    trimmed to what the catalogue output rule keeps: member names
    kebab-cased, enumerations lower-cased, every device-internal fact
    (a PCI function's position, an I2C address, a controller-bus address,
    NVRAM geometry, a crossbar's manufacturer or part id, a Router's port
    count, a flash's named views, an XIO attachment's decode mask and
    discovery widget) left for the device model that already owns it.
    `product` scopes topology= selection. Products with several profiles
    cannot use topology name alone to choose one at runtime.
    """
    result = {
        "name": topology["name"],
        "product": machine_name,
        "generation": _enum(topology["generation"]),
        "description": topology["description"],
        "nodes": [_node(node) for node in topology["nodes"]],
        "modules": _kebab_keys(topology["modules"]),
        "routers": [_router(router) for router in topology["routers"]],
        "cables": [_cable(link) for link in topology["links"]],
        "crossbars": [_crossbar(crossbar) for crossbar in topology["crossbars"]],
        **({"pci-host-bridges": [
            {"id": host["id"], "kind": _enum(host["kind"]),
             "xio-attachment-index": host["xio_attachment_index"],
             **({"compatibility-profile": host["compatibility_profile"]}
                if "compatibility_profile" in host else {})}
            for host in topology["pci_host_bridges"]
        ]} if topology.get("pci_host_bridges") else {}),
        "xio-attachments": [
            _xio_attachment(attachment) for attachment in topology["xio_attachments"]],
        "xio-slots": [_xio_slot(slot) for slot in topology["xio_slots"]],
        "io-boards": [_io_board(board) for board in topology["io_boards"]],
        "controllers": [_controller(controller) for controller in topology["controllers"]],
        "console": topology["console"],
        "junk-uart": topology["junk_uart"],
        "node-populations": [_node_population(row)
                             for row in topology["node_populations"]],
    }

    if topology.get("l1_peer_links"):
        result["l1-peer-links"] = _kebab_keys(topology["l1_peer_links"])
    if topology.get("xio_cables"):
        result["xio-cables"] = [_xio_cable(cable)
                                for cable in topology["xio_cables"]]
    if topology.get("io_peers"):
        result["io-peers"] = [_io_peer(peer) for peer in topology["io_peers"]]
    if topology.get("io_assemblies"):
        result["io-assemblies"] = [
            {**_kebab_keys(record), "kind": _enum(record["kind"])}
            for record in topology["io_assemblies"]]
    if "l1_management" in topology:
        result["l1-management"] = _kebab_keys(topology["l1_management"])
    if "ip27_firmware" in topology:
        result["ip27-firmware"] = _kebab_keys(topology["ip27_firmware"])
    if "ip35_firmware" in topology:
        result["ip35-firmware"] = _kebab_keys(topology["ip35_firmware"])
    if "processor_options" in topology:
        result["processor-options"] = _kebab_keys([
            {k: v for k, v in option.items() if k != "bare_id"}
            for option in topology["processor_options"]])
    if "graphics" in topology:
        result["graphics"] = _kebab_keys(topology["graphics"])
    if "ip53_runtime" in topology:
        result["ip53-runtime"] = _kebab_keys(topology["ip53_runtime"])
    if machine_default:
        result["machine-default"] = True
    if "board" in topology:
        result["board"] = topology["board"]
    board_slots = _board_slots_for(result)
    if board_slots:
        result["board-slots"] = board_slots
    return result

def _node_population(raw: dict) -> dict:
    """One node-population row. compile_model represents each accepted
    processor population as a bare list of per-node counts;
    SGIModelCpuPopulation wraps it in a record with one member (QAPI has
    no bare-list-of-lists member type), so this wraps here rather than
    passing the compiler's own shape through unchanged the way
    _kebab_keys does for a plain record.
    """
    return {
        "nodes": list(raw["nodes"]),
        "routers": list(raw["routers"]),
        "cables": list(raw["cables"]),
        "xio-slots": [{"slot": item["slot"],
                         "controlling-node": item["controlling_node"]}
                        for item in raw["xio_slots"]],
        "supported-cpu-populations": [
            {"cpus-per-node": list(population)}
            for population in raw["supported_cpu_populations"]],
        "grade": _enum(raw["grade"]),
    }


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

# The `-serial` line order a Hub-family launch places each backend on,
# structurally: ioc3_a (also the primary console), ioc3_b, elsc (the
# system controller's AUX port) and junk (the bring-up UART, node 0
# only) -- tools/podlib.py's `CHARDEV_IOC3_A`/`CHARDEV_IOC3_B`/
# `CHARDEV_SYSTEM_CONTROLLER`/`CHARDEV_BRINGUP_PORT` and `serial_args`,
# which every Hub-family launcher already calls in this order. A Bedrock
# node's L1 combines the console and the system controller dialogue on
# one UART instead (include/hw/mips/sgi/sn-machine.h's
# sgi_sn1_serial_line(): one `-serial chardev:l1` first).
_DS1742_ARGUMENT = "-drive if=none,id=sgi-ds1742-data-BOARD"
_DS1742_BYTES = 2048
_DS1742_CLOCK_BYTES = 16
_PFLASH_ARGUMENT = "-drive if=pflash,unit=N"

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
# The init-input kind that builds each generation's boot flash; the Altix
# 350's differs from its firmware kind because its store holds variables too.
_INIT_INPUT_KINDS = {**_BOOT_PROM_KINDS, "IA64": "altix350-prom"}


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


def _consoles_for(topology: dict, harness: dict,
                  fitted: tuple[int, ...] = (0,)) -> list[dict]:
    """Named serial endpoints exposed by the product's launch policy."""
    if topology["generation"] == "IP32":
        return [
            {"kind": "console", "node": 0, "argument": "-serial chardev:mace_a",
             "launcher-name": "mace-a"},
            {"kind": "second-port", "node": 0, "argument": "-serial chardev:mace_b",
             "launcher-name": "mace-b"},
        ]
    if topology["generation"] == "IA64":
        return [{"kind": "console" if not position else "system-controller",
                 "node": node,
                 "argument": "-serial chardev:" + (
                     f"l1_node{node}" if position else "l1"),
                 "launcher-name": f"l1-node{node}" if position else "l1"}
                for position, node in enumerate(
                    _ia64_l1_nodes(topology, fitted))]
    if topology["generation"] == "JAZZ":
        return [
            {"kind": "console", "node": 0, "argument": "-serial chardev:jazz_a",
             "launcher-name": "jazz-a"},
            {"kind": "second-port", "node": 0,
             "argument": "-serial chardev:jazz_b", "launcher-name": "jazz-b"},
        ]
    if topology["generation"] in ("IP20", "IP12"):
        # The board's two serial connectors, labelled 1 and 2.
        return [{"kind": "console", "node": 0,
                 "argument": "-serial chardev:serial_1",
                 "launcher-name": "serial-1"},
                {"kind": "second-port", "node": 0,
                 "argument": "-serial chardev:serial_2",
                 "launcher-name": "serial-2"}]
    if topology["generation"] == "IP30":
        return [
            {"kind": "console", "node": 0, "argument": "-serial chardev:ioc3_a"},
            {"kind": "second-port", "node": 0, "argument": "-serial chardev:ioc3_b"},
        ]
    if topology["generation"] == "SN1":
        # Each chassis has an L1 line. The first node's IOC3 serial A and
        # B follow its L1 (sn-machine.h's sgi_sn1_serial_line()).
        consoles = [{"kind": "console" if harness["console"] == "l1-uart"
                     else "system-controller", "node": 0,
                     "argument": "-serial chardev:l1",
                     "line": _sn1_serial_line(0, 0)}]
        ports = harness.get("ioc3_serial_ports",
                            ["ioc3-serial-a"]
                            if harness["console"] == "ioc3-serial-a" else [])
        for port in sorted(ports):
            consoles.append({
                "kind": ("console" if harness["console"] == port
                         else "second-port"),
                "node": 0,
                "argument": f"-serial chardev:ioc3_{port[-1]}",
                "line": _sn1_serial_line(0, 1 + (port[-1] == "b")),
            })
        for controller in topology["controllers"]:
            nodes = topology["modules"][controller["module_index"]]["nodes"]
            if not nodes:
                continue
            node = nodes[0]
            if controller["kind"] == "L1" and node:
                consoles.append({
                    "kind": "system-controller", "node": node,
                    "argument": f"-serial chardev:l1_node{node}",
                    "line": _sn1_serial_line(node, 0),
                })
        return consoles
    consoles = [
        {"kind": "console", "node": 0, "argument": "-serial chardev:ioc3_a"},
        {"kind": "second-port", "node": 0, "argument": "-serial chardev:ioc3_b"},
        {"kind": "system-controller", "node": 0, "argument": "-serial chardev:elsc"},
    ]
    if topology["junk_uart"] != -1:
        consoles.append({
            "kind": "junk-uart", "node": topology["junk_uart"],
            "argument": "-serial chardev:junk",
        })
    return consoles


def _ip53_console_records(topology: dict, harness: dict,
                          population_nodes: tuple[int, ...]) -> list[dict]:
    """Project authored IP53 endpoints into one offering's node population.

    Input records bind to stable topology node IDs.  The output keeps the
    existing SGIModelConsole meaning: ``node`` is the owner's index in the
    full topology node array, not a launcher endpoint identity.
    """
    if harness.get("launch_recipe") != "ip53-discovery":
        raise ValueError("console_records require launch_recipe ip53-discovery")
    console_policy = harness.get("console")
    if console_policy not in ("l1-uart", "ip53-ioc4"):
        raise ValueError(
            "ip53-discovery requires an explicit L1 or IOC4 console policy"
        )
    records = harness.get("console_records")
    if not isinstance(records, list) or not records:
        raise ValueError("ip53-discovery requires authored console_records")

    topology_nodes = topology["nodes"]
    node_indices = {node["id"]: index
                    for index, node in enumerate(topology_nodes)}
    if len(node_indices) != len(topology_nodes):
        raise ValueError("IP53 console topology node IDs must be unique")
    if (len(set(population_nodes)) != len(population_nodes) or
            any(index < 0 or index >= len(topology_nodes)
                for index in population_nodes)):
        raise ValueError("IP53 console population has invalid node indices")
    selected_nodes = set(population_nodes)

    allowed_kinds = {
        "console", "second-port", "system-controller", "junk-uart",
    }
    launcher_names: set[str] = set()
    bindings: set[str] = set()
    projected = []
    for record in records:
        if (not isinstance(record, dict) or
                not isinstance(record.get("kind"), str) or
                record["kind"] not in allowed_kinds):
            raise ValueError("IP53 console record has an unsupported role")
        node_id = record.get("node_id")
        if not isinstance(node_id, str) or node_id not in node_indices:
            raise ValueError(
                f"IP53 console record names unknown node id {node_id!r}"
            )
        argument = record.get("argument")
        match = (re.fullmatch(r"-serial chardev:([a-z][a-z0-9_-]*)",
                              argument)
                 if isinstance(argument, str) else None)
        if match is None:
            raise ValueError(
                "IP53 console argument must be a serial chardev binding"
            )
        launcher_name = record.get("launcher_name")
        if launcher_name is not None:
            if (not isinstance(launcher_name, str) or
                    not re.fullmatch(r"[a-z][a-z0-9-]*", launcher_name)):
                raise ValueError("IP53 console launcher name is invalid")

        node_index = node_indices[node_id]
        if node_index not in selected_nodes:
            continue
        if argument in bindings:
            raise ValueError(
                "IP53 console records contain a duplicate binding in this offering"
            )
        bindings.add(argument)
        if launcher_name is not None:
            if launcher_name in launcher_names:
                raise ValueError(
                    "IP53 console records contain a duplicate name in this offering"
                )
            launcher_names.add(launcher_name)
        projected_record = {
            "kind": record["kind"], "node": node_index,
            "argument": argument,
        }
        if launcher_name is not None:
            projected_record["launcher-name"] = launcher_name
        projected.append(projected_record)

    primary = [record for record in projected if record["kind"] == "console"]
    if len(primary) != 1 or "launcher-name" not in primary[0]:
        raise ValueError(
            "each ip53-discovery offering requires one named primary console"
        )
    primary_binding = primary[0]["argument"]
    primary_name = primary[0]["launcher-name"]
    if console_policy == "l1-uart":
        if primary_name != "l1" or primary_binding != "-serial chardev:l1":
            raise ValueError(
                "l1-uart console policy must match its named L1 record"
            )
    else:
        endpoint = re.fullmatch(r"ioc4-serial-([0-3])", primary_name)
        if (endpoint is None or
                primary_binding != f"-serial chardev:ioc4_serial_{endpoint[1]}"):
            raise ValueError(
                "ip53-ioc4 console policy must match its named primary IOC4 record"
            )
    return projected


# Each onboard Ethernet a board's PCI functions can carry, keyed by the
# catalogue's spelling of the function kind (`_enum`): the offering kind,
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
        return [{"kind": "mace-ethernet", "argument": "-netdev ...,id=net0",
                 "nic-model": "sgi-mace-eth", "nic-mac-option": "macaddr",
                 "index": 0, "interface": "ec0", "default": True,
                 "required": False,
                 "mac": {"derived": True, "machine-property": "mac",
                         "offset": 0,
                         "default-address": _mac_text(_BOARD_DEFAULT_MAC)}}]
    if topology["generation"] in ("IP20", "IP12"):
        # The Seeq 8003 behind the HPC1; its address is the machine's mac,
        # which the machine also writes to the EEPROM the PROM reads it from.
        return [{"kind": "seeq8003-ethernet", "argument": "-netdev ...,id=net0",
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
                 "argument": f"-netdev ...,id=net{offset}",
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
        return [{"kind": "dp83932-ethernet", "argument": "-netdev ...,id=net0",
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
            offering_kind, nic_model, prefix = _ONBOARD_ETHERNETS[kind]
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
                "kind": offering_kind,
                "argument": f"-netdev ...,id=net{offset}",
                "nic-model": nic_model,
                "nic-mac-option": "macaddr",
                "index": unit,
                "interface": f"{prefix}{unit}",
                "default": not networks,
                "required": False,
                "mac": mac,
            })
    return networks


def default_topology(
    machine_name: str, product_models: dict[str, dict]
) -> str | None:
    """Return the topology QEMU builds when no topology= is given, if any."""
    from .registry import PRODUCTS_REQUIRING_EXPLICIT_TOPOLOGY

    if machine_name in PRODUCTS_REQUIRING_EXPLICIT_TOPOLOGY:
        return None
    return product_models[machine_name]["composition"]["product"]


def _product_facts(machine_name: str, product_models: dict[str, dict]) -> dict:
    """The harness-policy facts for one runtime product, resolved from its
    own base model-input file through the product-model registry. A
    topology that shares this product's name but carries no
    `machine.harness` block of its own (Origin 200's dual-module form)
    borrows these facts rather than going without.
    """
    machine = product_models[machine_name]["machine"]
    harness = machine["harness"]
    firmware_payload = machine["emulation"].get("firmware_payload")
    default_firmware_asset = harness.get("default_firmware_asset")
    if default_firmware_asset is not None:
        firmware_asset = default_firmware_asset
        firmware_sha256 = None
    elif firmware_payload is not None:
        firmware_asset = "assets/" + firmware_payload["path"]
        firmware_sha256 = firmware_payload.get("sha256")
    else:
        firmware_asset = firmware_sha256 = None
    second_selection = (
        firmware_payload.get("second_selection") if firmware_payload else None
    )
    boot_flash_bytes = (
        2 * int(second_selection["size"], 0) if second_selection else None
    )
    return {
        "harness": harness,
        "boot_flash_bytes": boot_flash_bytes,
        "firmware_argument": (
            firmware_payload["argument"] if firmware_payload is not None
            else "-bios"
        ),
        "firmware_asset": firmware_asset,
        "firmware_sha256": firmware_sha256,
    }


def _timekeeper_board(board: dict, harness: dict) -> bool:
    """Whether a board carries a Timekeeper whose NVRAM persists: a selected
    system Timekeeper, unless the product turns it off, or a base I/O
    design's own IOC3 Timekeeper."""
    if board.get("system_timekeeper"):
        return harness.get("timekeeper_nvram", True)
    return (board["board_kind"] in _TIMEKEEPER_BOARD_KINDS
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


def _storage_for(topology: dict, harness: dict, product: dict,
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
            size = product["boot_flash_bytes"]
            if size is None:
                raise ValueError(
                    f"'{topology['name']}' has a Bedrock node but no "
                    "firmware_payload.second_selection to size its flash")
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
        for board in boards if _timekeeper_board(board, harness)]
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


def _init_inputs_for(topology: dict, storage: list[dict]) -> list[dict]:
    """The images creating a new machine's storage needs, one per
    `initial` source its `storage` list names."""
    if topology["generation"] == "JAZZ":
        return []
    if _shub2(topology):
        return []
    if topology["generation"] in ("IP20", "IP12"):
        return []
    inputs = [{"name": "boot-prom",
               "kind": _INIT_INPUT_KINDS[topology["generation"]],
               "required": True}]
    if any(item["initial"] == "io-prom" for item in storage):
        inputs.append({"name": "io-prom", "kind": "io6-prom",
                       "required": True})
    return inputs


def _resources_for(topology: dict, harness: dict, product: dict,
                   dimms_per_node: tuple[int, ...],
                   nodes: int,
                   population_nodes: tuple[int, ...]) -> list[dict]:
    """The catalogue's `resources` list for one offering: identity and SPD
    inputs a launcher may supply beyond its writable `storage`.
    """
    resources = []
    def ds1742_board_survives(board: dict) -> bool:
        return (board.get("ds1742") is True and
                _board_node(topology, board) in population_nodes)

    ds1742_board_ids = sorted(
        board["id"] for board in topology["io_boards"]
        if ds1742_board_survives(board)
    )
    if ds1742_board_ids:
        if (len(set(ds1742_board_ids)) != len(ds1742_board_ids) or
                any(not re.fullmatch(r"[a-z][a-z0-9-]*", board_id)
                    for board_id in ds1742_board_ids)):
            raise ValueError("DS1742 resource owners must be unique stable board IDs")
        resources.append({
            "kind": "ds1742", "scope": "board",
            "count": len(ds1742_board_ids), "board-ids": ds1742_board_ids,
            "argument": _DS1742_ARGUMENT, "part": "ds1742",
            "size": _DS1742_BYTES, "clock-reference": True,
        })
    if harness.get("requires_per_node_flash"):
        resources.append({
            "kind": "boot-flash", "scope": "node", "count": nodes,
            "size": topology["nodes"][0]["flash"]["size"],
            "argument": _PFLASH_ARGUMENT,
        })
    elif harness.get("has_managed_boot_flash"):
        resources.append({
            "kind": "boot-flash", "scope": "board", "count": nodes,
            "size": product["boot_flash_bytes"],
            "argument": _PFLASH_ARGUMENT,
        })
    # Origin 300's raw identity and SPD record overrides: the machine's
    # chassis-eeprom and board-eeprom arrays (one pair per board: the node
    # board and the IO-8) and spd-eeprom (one record per fitted DIMM).
    # Nothing records a byte size for these chips, so this catalogue does
    # not invent one. Each chassis's L1 reads
    # its own pair, so a two-chassis topology has twice as many. The L1
    # count stands in for the chassis count: every Origin 300 chassis has
    # exactly one L1, and no other controller kind carries these inputs.
    identity_inputs = harness.get("identity_inputs", ())
    chassis = max(1, sum(1 for controller in topology["controllers"]
                         if controller["kind"] == "L1"))
    if "chassis-eeprom" in identity_inputs:
        resources.append({
            "kind": "identity-eeprom", "scope": "board",
            "count": len(harness["identity_record_slots"]) * chassis,
            "size": None, "argument": "chassis-eeprom.N=",
        })
    if "board-eeprom" in identity_inputs:
        resources.append({
            "kind": "identity-eeprom", "scope": "board",
            "count": len(harness["identity_record_slots"]) * chassis,
            "size": None, "argument": "board-eeprom.N=",
        })
    if "spd-eeprom" in identity_inputs:
        resources.append({
            "kind": "spd-eeprom", "scope": "dimm",
            "count": sum(dimms_per_node),
            "size": None, "argument": "spd-eeprom.N=",
        })
    return resources


def _machine_options(machine_name: str, topology: dict, nodes: int,
                     processor: str | None = None,
                     population: tuple[int, ...] | None = None) -> str:
    """The `-M` value selecting one offering: product, topology and node
    count, the same three for every machine, the per-node CPU split where
    the CPU total alone does not name one population, and the processor
    module where it is not the topology's default. The topology name fixes
    the board."""
    if topology["generation"] == "IA64":
        # A product named for its topology needs no options for one node.
        return (machine_name if nodes == 1 and topology["name"] == machine_name
                else f"{machine_name},topology={topology['name']},"
                     f"nodes={nodes}")
    if topology["generation"] in ("JAZZ", "IP20"):
        return machine_name
    if topology["generation"] == "IP12":
        # -cpu picks this board too; the topology is what the tools read.
        return f"{machine_name},topology={topology['name']}"
    if topology["generation"] == "IP32":
        return (machine_name if processor is None
                else f"{machine_name},processor={processor}")
    options = f"{machine_name},topology={topology['name']},nodes={nodes}"
    if population is not None:
        options += ",population=" + ":".join(str(c) for c in population)
    return options if processor is None else f"{options},processor={processor}"


# Resource kinds the offering's settings replace: the identity and SPD
# records a caller may give.
_SETTING_RESOURCES = ("identity-eeprom", "spd-eeprom")

# Suffix of the qemu-system-<target> binary that runs an offering.
_EMULATOR_TARGET = "mips64"
_IA64_EMULATOR_TARGET = "ia64"
# The Jazz machines are little-endian: their PROM faults on the big-endian
# mips64 emulator.
_JAZZ_EMULATOR_TARGET = "mips64el"
_EMULATOR_TARGETS = {"IA64": _IA64_EMULATOR_TARGET,
                     "JAZZ": _JAZZ_EMULATOR_TARGET}


def _offering_id(topology: dict, cpu_population: tuple[int, ...],
                 processor: str | None) -> str:
    """`TOPOLOGY.POPULATION[.PROCESSOR]`: the topology's name, each node's
    CPU count joined by `-`, and the processor's id when the topology
    offers more than one. `.` separates the fields, since names contain
    `-`."""
    result = f"{topology['name']}." + "-".join(str(c) for c in cpu_population)
    return result if processor is None else f"{result}.{processor}"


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


def _is_ip53_runtime_profile(model: dict) -> bool:
    emulation = model.get("machine", {}).get("emulation", {})
    expected = ip53_runtime_profile(model)
    return (expected is not None
            and emulation.get("machine_name") == expected[0]
            and emulation.get("profile") == expected[1]
            and model.get("machine", {}).get("harness", {}).get(
                "launch_recipe") == "ip53-discovery")


def _validate_ip53_runtime_consoles(model: dict, topology: dict) -> None:
    harness = model["machine"].get("harness", {})
    records = harness.get("console_records")
    policy = harness.get("console")
    if (policy not in ("l1-uart", "ip53-ioc4")
            or len(topology["nodes"]) != 1
            or not isinstance(records, list)
            or len(records) != 5
            or any(not isinstance(record, dict) for record in records)
            or any(record.get("node_id") != topology["nodes"][0]["id"]
                   for record in records)):
        raise ValueError(
            "IP53 runtime profile requires five ordered single-node serial bindings"
        )
    l1 = ("l1", "-serial chardev:l1")
    ports = [(f"ioc4-serial-{index}",
              f"-serial chardev:ioc4_serial_{index}") for index in range(4)]
    if policy == "l1-uart":
        expected = [("console", *l1)] + [
            ("second-port", name, argument) for name, argument in ports]
        candidates = [expected]
    else:
        candidates = [[("system-controller", *l1)] + [
            ("console" if index == primary else "second-port", name, argument)
            for index, (name, argument) in enumerate(ports)
        ] for primary in range(4)]
    actual = [(record.get("kind"), record.get("launcher_name"),
               record.get("argument")) for record in records]
    if actual not in candidates:
        raise ValueError(
            "IP53 runtime profile requires five ordered single-node serial bindings"
        )


def _validate_export_profiles(model: dict, topology: dict) -> None:
    hosts = topology.get("pci_host_bridges", [])
    experimental = any(
        host.get("compatibility_profile") == "pic-rev3-bedrock-compat"
        for host in hosts)
    tezro_compat = any(
        host.get("compatibility_profile") ==
        "pic-rev3-bedrock-tezro-compat" for host in hosts)
    if experimental and not _is_ip53_runtime_profile(model):
        raise CompileError(
            "experimental PIC profile requires a registered IP53 profile")
    if tezro_compat and not _is_ip53_runtime_profile(model):
        raise CompileError(
            "Tezro PIC profile requires a registered IP53 profile")
    if any("compatibility_profile" in host
           and host.get("compatibility_profile") not in {
               "pic-rev3-bedrock-compat",
               "pic-rev3-bedrock-tezro-compat",
           } for host in hosts):
        raise CompileError("qtest-only PIC profile cannot be exported as a product")


def _l2_link_lines(topology: dict, nodes: tuple[int, ...],
                   line, authored: bool) -> list[dict]:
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
    3900). Rack height is not in the topology data, so "no routers" stands
    in for the short rack. It matches every current offering (the
    routerless ones are the Origin 3200 and Onyx 3200 short racks) but is
    a proxy, to be revisited if a routerless tall rack is added. Only the
    optional links name the l2-controller setting that fits them, and so
    do the links of a model that authors the setting's default
    (@authored), a default of on or off."""
    optional = not topology["routers"] or authored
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
        if optional:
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


def _pimm_psc(processor: dict | None):
    if processor is None:
        return None
    return _PIMM_PSC.get((processor["kind"], processor["clock_hz"] // 10**6,
                          processor["cache_mib"]))


def _l1_firmware_lines(topology: dict, nodes: tuple[int, ...], line,
                       lines: list[dict], processor=None,
                       cpus=()) -> list[dict]:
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
        # A module for each pair of processors, all of the machine's part.
        psc = _pimm_psc(processor)
        modules = (cpus[node] + 1) // 2 if psc is not None else 0
        # Each C-brick's own serial: the PROM names a hub by it.
        links.append(board_line(
            f"l1-board{suffix}", index, node, "cbrick",
            {**{f"node-board-{key}": board[key]
                for key in ("name", "part", "revision") if board[key]},
             **{f"pimm{n}-psc": psc for n in range(min(modules, 2))},
             "identity-index": node}))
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


def _serial_lines_for(topology: dict, machine_name: str,
                      launch_recipe: str | None, consoles: list[dict],
                      tablet: bool, nodes: tuple[int, ...],
                      l2_authored: bool = False, processor=None,
                      cpus=()) -> list[dict]:
    """Every serial line a launch backs, with its -serial position, as
    the machines read them: the console, the system controller's, the
    second IOC3 port (the tablet's, where a launch drives one), and the
    lines the machine's transmit records come out on. A line the machine
    reads that a launch leaves unconnected is listed too, so the
    positions are complete. The Origin 3000 C-brick L1s' links to a rack
    L2 follow, bound by property rather than by position."""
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
    if launch_recipe == "ip53-discovery":
        return [line(c["launcher-name"], c["argument"].split(":")[1],
                     {"console": "console",
                      "system-controller": "system-controller"}.get(
                          c["kind"], "second-port"), serial=index)
                for index, c in enumerate(consoles)]
    b_kind = "tablet" if tablet else "second-port"
    if generation == "SN1":
        lines = [line("l1", "l1", "console" if any(
                     c["kind"] == "console" and "l1" in c["argument"]
                     for c in consoles) else "system-controller", serial=0),
                 line("ioc3-a", "ioc3_a", "second-port", serial=1),
                 line("ioc3-b", "ioc3_b", b_kind, serial=2),
                 line("ioc3-a-record", "ioc3_a_record", "record", serial=3),
                 line("ioc3-b-record", "ioc3_b_record", "record", serial=4)]
        for c in consoles:
            if c["kind"] == "system-controller" and c["node"]:
                lines.append(line(f"l1-node{c['node']}",
                                  f"l1_node{c['node']}",
                                  "system-controller", node=c["node"],
                                  serial=c["line"]))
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
        if machine_name == "origin3000":
            lines += _l2_link_lines(topology, nodes, line, l2_authored)
            lines += _l1_firmware_lines(topology, nodes, line, lines,
                                         processor, cpus)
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
    if machine_name in ("origin2000", "onyx2"):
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


# The Octane's PCI shoehorn, as real Octane inventories print it (part
# 030-1275-004 revision A, not the photographed label's -002 revision B),
# with the one slot at PCI device 1 and a flash window that reads high with
# no part fitted.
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


def _ip30_board_slots(result: dict) -> list[dict]:
    """The Octane's slots for a board other than a graphics pipe: a PCI
    shoehorn in each of the XIO slots a pipe can take, and the PCI module
    in the port of its own."""
    def slot(name, description, product):
        key, text, device, props = product
        return {
            "name": name, "description": description,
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


def _board_slots_for(result: dict) -> list[dict]:
    """The slots of one rendered topology that take a board other than a
    graphics pipe: the BaseIO slot, whose card QEMU builds before any
    -device exists and so a launch picks with a machine property, and the
    empty XIO slots, which take each XIO card by -device slot=NAME."""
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
                "properties": [{"name": "baseio-preset", "value": name}],
            } for name in products]})
    for xio in result["xio-slots"]:
        slots.append({
            "name": xio["label"],
            "description": "an empty XIO slot",
            "products": [{
                "product": name, "description": text, "kind": "device",
                "device": device,
                "properties": [{"name": key, "value": value}
                               for key, value in props],
            } for name, text, device, props in _BOARD_PRODUCTS]})
    return slots


def _offerings_for(model: dict, topology: dict,
                   product_models: dict[str, dict]) -> list[dict]:
    """One offering per node-population row and accepted CPU population
    this compiled topology names, the largest row first, since that is
    what the machine fits by default. Each carries its product's harness
    facts (`_product_facts`) plus what the compiled topology and its own
    resolved model already carry -- never a second, hand-authored copy of
    any of them. A row graded unknown is left out: QEMU refuses it.
    """
    configuration_name = topology["name"]
    machine_name = model["machine"]["emulation"]["machine_name"]
    product = _product_facts(machine_name, product_models)
    harness = product["harness"]
    # Launch preparation and endpoint records describe this selected model's
    # authored runtime inputs. Product facts remain the source for defaults.
    model_harness = model["machine"].get("harness", {})
    # The model's own default for the l2-controller setting, where it
    # authors one; the generator reads it and holds no table of topologies.
    l2_default = model["machine"]["emulation"].get("l2_controller")
    launch_harness = dict(harness)
    for field in ("launch_recipe", "console_records"):
        if field in model_harness:
            launch_harness[field] = model_harness[field]
    if model_harness.get("launch_recipe") == "ip53-discovery":
        if "console" not in model_harness:
            raise ValueError("ip53-discovery requires an explicit console policy")
        launch_harness["console"] = model_harness["console"]
    experiment = _is_ip53_runtime_profile(model)
    if experiment:
        _validate_ip53_runtime_consoles(model, topology)
    population = model["composition"]["population"]
    dimms_per_node = tuple(population["dimms_per_node"])
    node = topology["nodes"][0]
    default_memory = tuple(population["memory_mib_per_node"])
    if len(set(default_memory)) != 1:
        raise ValueError(
            f"'{configuration_name}' has heterogeneous per-node memory "
            f"{default_memory}; the catalogue's offerings need one default"
        )
    launch_recipe = launch_harness.get("launch_recipe")
    if launch_recipe not in (None, "ip53-discovery", "ip32", "ia64", "jazz",
                             "ip20", "ip12"):
        raise ValueError(f"unsupported offering launch recipe {launch_recipe!r}")
    if (launch_recipe == "ip32") != (topology["generation"] == "IP32"):
        raise ValueError("IP32 requires its own launch recipe")
    if (launch_recipe == "ia64") != (topology["generation"] == "IA64"):
        raise ValueError("IA64 requires its own launch recipe")
    if (launch_recipe == "jazz") != (topology["generation"] == "JAZZ"):
        raise ValueError("JAZZ requires its own launch recipe")
    if (launch_recipe == "ip20") != (topology["generation"] == "IP20"):
        raise ValueError("IP20 requires its own launch recipe")
    if (launch_recipe == "ip12") != (topology["generation"] == "IP12"):
        raise ValueError("IP12 requires its own launch recipe")
    if launch_recipe is None and (
            "console_records" in launch_harness or
            model_harness.get("console") == "ip53-ioc4" or
            harness["console"] == "ip53-ioc4"):
        raise ValueError(
            "IP53 console policy and records require ip53-discovery"
        )
    if launch_recipe == "ip53-discovery" and launch_harness["console"] not in (
            "l1-uart", "ip53-ioc4"):
        raise ValueError(
            "ip53-discovery requires an explicit L1 or IOC4 console policy"
        )
    # A planned product is not exported, so it may wait for a reproduced guest.
    # A topology may author an empty list of its own: it is built and its
    # firmware boots, but no guest has run on it.
    guests = list(harness["supported_guests"])
    no_guest_run = model_harness.get("supported_guests") == []
    if no_guest_run:
        guests = []
    if (not guests and not no_guest_run and
            machine_name not in PLANNED_PRODUCTS):
        raise ValueError(
            f"{machine_name} lists no supported guest; a launcher refuses a "
            "guest an offering does not name")
    # A board variant may boot a PROM of its own (the Indigo's two boards).
    payload = model["machine"]["emulation"].get("firmware_payload")
    if payload is not None and "default_firmware_asset" not in harness:
        product = {**product, "firmware_asset": "assets/" + payload["path"],
                   "firmware_sha256": payload.get("sha256")}
    firmware = {
        "kind": _BOOT_PROM_KINDS[topology["generation"]],
        "argument": ("rom-image=" if topology["generation"] == "IP32"
                     else product["firmware_argument"]),
        "asset": product["firmware_asset"],
        "size": node["flash"]["size"],
        "sha256": product["firmware_sha256"],
        "per-node-flash": harness.get(
            "requires_per_node_flash",
            topology["generation"] in ("SN0", "SN1")),
    }
    identity_inputs = harness.get("identity_inputs", ())
    recipe = model["machine"].get("harness", {}).get(
        "smdk", harness.get("smdk"))
    diagnostic = {"smdk": _kebab_keys(recipe)} if recipe is not None else {}
    offerings = []
    rows = sorted((row for row in topology["node_populations"]
                   if row["grade"] != "UNKNOWN"),
                  key=lambda row: -len(row["nodes"]))
    choices = _processor_choices(topology)
    for row in rows:
        nodes = len(row["nodes"])
        # -smp gives only a CPU total, so two splits of one total over the
        # same node count need population= to tell them apart.
        splits = [tuple(cpus) for other in rows if len(other["nodes"]) == nodes
                  for cpus in other["supported_cpu_populations"]]
        resources = _resources_for(topology, harness, product,
                                   dimms_per_node[:nodes], nodes,
                                   tuple(row["nodes"]))
        storage = _storage_for(topology, harness, product,
                               list(row["nodes"]))
        init_inputs = _init_inputs_for(topology, storage)
        consoles = (
            _ip53_console_records(topology, launch_harness, tuple(row["nodes"]))
            if launch_recipe == "ip53-discovery"
            else _consoles_for(topology, harness, tuple(row["nodes"]))
        )
        scsi_adapters = _scsi_adapters_for(topology, tuple(row["nodes"]))
        networks = _networks_for(topology, tuple(row["nodes"]))
        # A topology without the product's netboot interface names its own.
        netboot = harness["netboot_adapter"]
        if (networks and netboot not in {item["kind"] for item in networks}
                and "netboot_adapter" in model_harness):
            netboot = model_harness["netboot_adapter"]
        for choice, cpu_population in (
                (choice, cpu_population)
                for choice in choices
                for cpu_population in row["supported_cpu_populations"]
                if choice["cpus_per_node"] is None or
                set(cpu_population) <= set(choice["cpus_per_node"])):
            assembly = choice["assembly"]
            ambiguous = sum(sum(other) == sum(cpu_population)
                            for other in splits) > 1
            offerings.append({
                "id": _offering_id(
                    topology, tuple(cpu_population),
                    assembly["id"] if len(choices) > 1 and
                    not choice.get("bare_id") else None),
                "product": machine_name,
                "target": _EMULATOR_TARGETS.get(topology["generation"],
                                                _EMULATOR_TARGET),
                "topology": configuration_name,
                **({"default-topology": selected_default}
                   if (selected_default := default_topology(
                       machine_name, product_models)) is not None else {}),
                "display-name": model["machine"]["name"],
                "nodes": nodes,
                "machine-options": _machine_options(
                    machine_name, topology, nodes,
                    None if choice["default"] else assembly["id"],
                    tuple(cpu_population) if ambiguous else None),
                "cpus-per-node": list(cpu_population),
                "dimms-per-node": list(dimms_per_node[:nodes]),
                "smp": sum(cpu_population),
                "memory-per-node-mib": {
                    "default": default_memory[0],
                    "accepted": list(choice["accepted_memory_mib"]),
                },
                "processor": {
                    "id": assembly["id"],
                    "part": assembly["kind"], "clock-hz": assembly["clock_hz"],
                    "cache-mib": assembly["cache_mib"],
                },
                **({"firmware": {**firmware, "per-node-flash": firmware[
                       "per-node-flash"] or (launch_recipe == "ia64" and
                                             nodes > 1)}}
                   if launch_recipe in ("ip53-discovery", "ip32", "ia64",
                                        "jazz", "ip20", "ip12")
                   else {}),
                "init-inputs": init_inputs,
                "storage": storage,
                "resources": [item for item in resources
                              if item["kind"] not in _SETTING_RESOURCES],
                "scsi-adapters": scsi_adapters,
                "consoles": consoles,
                "networks": networks,
                "console": launch_harness["console"],
                **({"launch-recipe": launch_recipe}
                   if launch_recipe is not None else {}),
                "prom-dialogue": harness["prom_dialogue"],
                "netboot-adapter": netboot,
                **diagnostic,
                "supported-guests": guests,
                "install-media": list(harness["install_media"]),
                # A topology of a shared product may fit another part than
                # the product's default topology does (the Origin 3900's
                # R16000 against the Origin 3200's R12000).
                "default-cpu-model": (model_harness.get(
                                          "default_cpu_model",
                                          harness["default_cpu_model"])
                                      if choice["default"]
                                      else assembly["kind"]),
                "needs-debug-leds-off": harness.get(
                    "needs_debug_leds_off", False),
                "hostid-source": HOSTID_SOURCES[machine_name],
                "private-user-network": machine_name in PRIVATE_USER_NETWORK,
                "clock": clock_record(machine_name),
                "devices": {
                    **{k: v for k, v in DEVICES[machine_name].items()
                       if k != "audio"},
                    **({"audio": DEVICES[machine_name]["audio"]}
                       if "audio" in DEVICES[machine_name] else {})},
                "serial-lines": _serial_lines_for(
                    topology, machine_name, launch_recipe, consoles,
                    DEVICES[machine_name]["tablet"], tuple(row["nodes"]),
                    l2_default is not None, assembly,
                    tuple(cpu_population)),
            })
            offering = offerings[-1]
            settings, groups = offering_settings(
                {**offering, "resources": resources}, topology,
                assembly.get("prid"), assembly.get("fpu_prid"),
                choice.get("board_id_word"), l2_default)
            offering["settings"] = settings
            offering["setting-groups"] = groups
            if "parts" in model["machine"]["emulation"] and choice["default"]:
                offering.update(_preset_fields(model, topology, choice))
    _link_presets(offerings)
    return offerings


def _cpu_part(assembly: dict) -> dict:
    """A processor module as a changeable part: its catalogue id, the
    short `PART-MHZ` name and a display name."""
    kind, mhz = assembly["kind"], assembly["clock_hz"] // 1000000
    return {"id": assembly["id"], "name": f"{kind.lower()}-{mhz}",
            "display-name": f"{kind} {mhz} MHz, "
                            f"{assembly['cache_mib']} MiB secondary cache"}


def _preset_fields(model: dict, topology: dict, choice: dict) -> dict:
    """A preset's product name, base system, default parts and changeable
    slots; `machine.emulation.parts` names each board slot's component."""
    emulation = model["machine"]["emulation"]
    components = {c["id"]: c for c in model["components"]}
    banks = topology["nodes"][0]["bank_mib"]
    total = sum(banks)
    default = {slot: {"id": ident, "display-name": components[ident]["name"]}
               for slot, ident in emulation["parts"].items()}
    return {
        "product-name": emulation["product_name"],
        "base-system": model["machine"]["board_ip"].lower(),
        "default-parts": {
            "cpu": _cpu_part(choice["assembly"]), **default,
            # The id is the total in MiB, as each changeable memory value's is.
            "memory": {"id": str(total),
                       "display-name": f"{total} MiB "
                                       f"({len(banks)} x {banks[0]} MiB)"},
        },
        "changeable-parts": [
            {"slot": "cpu", "option": "--cpu", "values": [
                _cpu_part(o["assembly"])
                for o in topology.get("processor_options", [])]},
            {"slot": "memory", "option": "--memory", "values": [
                {"id": str(mib), "display-name": f"{mib} MiB"}
                for mib in choice["accepted_memory_mib"]]},
        ],
    }


def _link_presets(offerings: list[dict]) -> None:
    """Link each changeable module to its offering; refuse an offering of a
    preset's product that no preset names or that needs a missing value."""
    ids = {(o["product"], o["topology"], o["processor"]["id"]): o["id"]
           for o in offerings}
    named = set()
    for offering in offerings:
        for part in offering.get("changeable-parts", []):
            if part["slot"] == "cpu":
                for value in part["values"]:
                    other = ids[(offering["product"], offering["topology"],
                                 value["id"])]
                    # The preset's own module names no other offering.
                    if other != offering["id"]:
                        value["offering"] = other
                        named.add(other)
    presets = {(o["product"], o["topology"]) for o in offerings
               if "default-parts" in o}
    for offering in offerings:
        # An app launches a preset and each of its parts without asking,
        # so every setting they require must carry a value.
        if (offering["product"], offering["topology"]) in presets:
            bare = [s["name"] for s in offering["settings"]
                    if s["required"] and "default" not in s]
            if bare:
                raise ValueError(
                    f"offering '{offering['id']}' requires {bare} with no "
                    "default, so a preset could not launch it")
        if ((offering["product"], offering["topology"]) in presets and
                "default-parts" not in offering and
                offering["id"] not in named):
            raise ValueError(
                f"offering '{offering['id']}' is not a preset and no "
                "preset's changeable-parts names it")


def render_catalogue_json(models: list[dict], *,
                          product_models: dict[str, dict],
                          references: list[dict] | None = None,
                          compiled: list[dict] | None = None) -> str:
    """The compiled catalogue: `topologies` and `offerings`, one
    schema-versioned JSON document with no provenance in it. `models` is
    every emulation-target configuration's
    resolved system model, compiled here the same way
    `model_qemu.render_qemu_inputs` compiles them for the catalogue.
    """
    topologies = []
    offerings = []
    for index, model in enumerate(models):
        topology = (compiled[index] if compiled is not None
                    else compile_model(model))
        _validate_export_profiles(model, topology)
        machine_name = model["machine"]["emulation"]["machine_name"]
        # The -M machine describes itself from its product's own base
        # model, whether or not the product also requires topology=; of a
        # composition's board variants, from its default one.
        base = product_models[machine_name]
        topologies.append(_render_topology(
            topology, machine_name,
            topology["name"] == base["composition"]["product"]
            and model_variant(model) == model_variant(base)))
        offerings.extend(_offerings_for(model, topology, product_models))
    catalogue = {
        "schema": "sgi-machines",
        # 3: offerings carry an id; topology names are unique, so a name
        # fixes the board and no selection spells board=.
        "version": 3,
        # QAPI's optional-member convention: an absent key, never a JSON
        # null, so both sections drop their None values; the harness reads
        # them with .get().
        "topologies": [_strip_none(topology) for topology in topologies],
        "offerings": [_strip_none(offering) for offering in offerings],
        "setting-definitions": SETTING_DEFINITIONS,
        "references": sorted(references or [], key=lambda row: row["name"]),
    }
    return json.dumps(catalogue, indent=2, sort_keys=True) + "\n"
