# SPDX-License-Identifier: BSD-3-Clause

"""Supported product names and their authored model inputs."""

PRODUCT_MODELS = {
    "o2": "o2",
    "o2plus": "o2plus",
    "fuel": "fuel",
    "origin200": "origin200",
    "origin2000": "origin2000-rack",
    "origin300": "origin300",
    "origin3000": "origin3200",
    "origin350": "origin350",
    "onyx4": "onyx4",
    "onyx350": "onyx350",
    "tezro": "tezro",
    "onyx2": "onyx2-rack",
    "octane": "octane",
    "octane2": "octane2",
    "altix330": "altix330",
    "altix350": "altix350",
    "magnum": "magnum",
    "altix3000": "altix3300",
    "altix4700": "altix4700-iru",
    "prism": "prism-power",
    "indigo-r4000": "indigo-r4000",
    "indigo-r3000": "indigo-r3000",
}
PRODUCT_NAMES = tuple(PRODUCT_MODELS)
# Products every one of whose offerings is planned: the model input compiles,
# but no machine builds it, so the catalogue does not list it.
PLANNED_PRODUCTS = ("altix4700",)
IMPLEMENTED_TOPOLOGIES = (
    "o2", "o2plus",
    "fuel",
    "octane", "octane2", "origin200", "origin200-dual", "origin2000-rack", "origin300",
    "origin2000-deskside", "origin200-gigachannel-loopback",
    "origin300-two-chassis", "origin200-gigachannel", "onyx2-rack",
    "origin3200",
    "origin3200-two-ibricks",
    "origin3200-xbrick",
    "origin3200-with-pbrick",
    "origin3200-with-pxbrick",
    "origin3200-with-ixbrick",
    "origin3400",
    "origin3400-two-routers",
    "origin3400-two-partitions",
    "origin3800",
    "origin3800-high-bandwidth",
    "origin3800-64p",
    "origin3800-128p",
    "origin3800-256p",
    "origin3800-288p",
    "origin3800-320p",
    "origin3800-352p",
    "origin3800-384p",
    "origin3800-416p",
    "origin3800-448p",
    "origin3800-480p",
    "origin3800-512p",
    "origin3900-ip53",
    "origin3900-ip59",
    "origin3900-memory-node",
    "origin3900-with-ixbrick",
    "origin3900-4cx",
    "origin3900-6cx",
    "origin3900-8cx",
    "origin3900-10cx",
    "origin3900-12cx",
    "origin3900-14cx",
    "origin3900-16cx",
    "origin3900-18cx",
    "origin3900-20cx",
    "origin3900-22cx",
    "origin3900-24cx",
    "origin3900-26cx",
    "origin3900-28cx",
    "origin3900-30cx",
    "origin3900-32cx",
    "onyx3000",
    "onyx3400-ir",
    "onyx2-deskside",
    "origin300-numalink-pci-expansion",
    "origin300-pci-expansion",
    "origin350-ip53",
    "origin350-ip59",
    "onyx4",
    "onyx4-g2",
    "onyx350-ip53",
    "onyx350-ip59",
    "tezro-one-processor",
    "tezro-ip53",
    "tezro-ip59",
    "tezro-rack-ip53",
    "tezro-rack-ip59",
    "altix330",
    "altix350",
    "magnum",
    "altix3300",
    "altix350-ring",
    "altix350-single-plane",
    "altix350-dual-plane",
    "prism-power",
    "indigo-r4000",
    "indigo-r3000",
)

# The compositions that declare variants, by file name, each compiling to
# several topologies; every other composition compiles to the topology of
# its own name.
VARIANT_COMPOSITIONS = {
    "onyx4": ("onyx4", "onyx4-g2"),
    "origin350": ("origin350-ip53", "origin350-ip59"),
    "onyx350": ("onyx350-ip53", "onyx350-ip59"),
    "origin3900": ("origin3900-ip53", "origin3900-ip59"),
    "tezro": ("tezro-one-processor", "tezro-ip53", "tezro-ip59"),
    "tezro-rack": ("tezro-rack-ip53", "tezro-rack-ip59"),
}

# The authored compositions the implemented topologies compile from.
IMPLEMENTED_COMPOSITIONS = frozenset(
    name for name in IMPLEMENTED_TOPOLOGIES
    if not any(name in names for names in VARIANT_COMPOSITIONS.values())
) | frozenset(VARIANT_COMPOSITIONS)

# Authored reference compositions are useful for comparing product topology,
# but their unresolved hardware inputs keep them out of the runtime catalogue.
PRODUCTS_REQUIRING_EXPLICIT_TOPOLOGY = ("onyx350", "tezro")

REFERENCE_TOPOLOGIES = (
    "origin350-reference",
    "onyx350-base",
    "onyx350-observed-module",
    "tezro-reference",
    "tezro-rack-two-enclosure",
    "onyx4-g2n",
)

# The IP53-family runtime profiles: topology name to the QEMU machine name
# and the emulation profile it must carry. The ip59 entries are the same
# products with the 1 GHz node board and processors.
IP53_RUNTIME_PROFILES = {
    "origin350-ip53": ("origin350", "ip53-origin350"),
    "origin350-ip59": ("origin350", "ip59-origin350"),
    "onyx4": ("onyx4", "ip59-onyx4"),
    "onyx4-g2": ("onyx4", "ip59-onyx4"),
    "onyx350-ip53": ("onyx350", "ip53-onyx350"),
    "onyx350-ip59": ("onyx350", "ip59-onyx350"),
    "tezro-one-processor": ("tezro", "tezro-serial-compat"),
    "tezro-ip53": ("tezro", "tezro-serial-compat"),
    "tezro-ip59": ("tezro", "ip59-tezro"),
    "tezro-rack-ip53": ("tezro", "tezro-rack-serial-compat"),
    "tezro-rack-ip59": ("tezro", "ip59-tezro-rack"),
}
TEZRO_RUNTIME_PRODUCTS = frozenset(
    product for product, (machine, _) in IP53_RUNTIME_PROFILES.items()
    if machine == "tezro")


def ip53_runtime_profile(model: dict) -> tuple[str, str] | None:
    """The (machine, emulation profile) the IP53-family runtime profile of
    @model's topology must carry, or None for no such profile."""
    return IP53_RUNTIME_PROFILES.get(
        model.get("composition", {}).get("product"))


# What the guest's host id derives from, by QEMU machine name: the system
# serial text, a serial per module, the station address, the O2's identity
# chip, or nothing, for a machine with no identity inputs.
HOSTID_SOURCES = {
    "origin300": "text", "origin350": "text", "origin3000": "text",
    "onyx350": "text", "onyx4": "text", "tezro": "text",
    "origin2000": "module", "onyx2": "module",
    "octane": "address", "octane2": "address", "fuel": "address",
    "origin200": "address",
    "o2": "o2", "o2plus": "o2",
    "altix330": "address", "altix350": "address", "altix3000": "address",
    "altix4700": "address", "prism": "address",
    "magnum": "none",
    "indigo-r4000": "address",
    "indigo-r3000": "address",
}

# The user-facing devices a launch may attach, by QEMU machine name.
# usb: an OHCI controller to put a keyboard and mouse on (read off each
# machine's device tree). tablet: a serial line a Wacom tablet can drive,
# the machines whose second IOC3 port a launch connects. audio: the
# device, whether it plays and captures, and the board product that fits
# it where the machine does not always have it.
DEVICES = {
    "fuel": {"usb": True, "tablet": True},
    "origin300": {"usb": True, "tablet": True},
    "origin3000": {"usb": True, "tablet": True},
    "origin200": {"usb": False, "tablet": True},
    "origin2000": {"usb": False, "tablet": True,
                   "audio": {"device": "sgi-rad1-audio", "output": True,
                             "input": True, "requires-product": "io6g"}},
    "onyx2": {"usb": False, "tablet": True,
              "audio": {"device": "sgi-rad1-audio", "output": True,
                        "input": True}},
    "octane": {"usb": False, "tablet": False,
               "audio": {"device": "sgi-rad1-octane", "output": True,
                         "input": True}},
    "octane2": {"usb": False, "tablet": False,
                "audio": {"device": "sgi-rad1-octane", "output": True,
                          "input": True}},
    "o2": {"usb": False, "tablet": False,
           "audio": {"device": "sgi-mace", "output": True, "input": True}},
    "o2plus": {"usb": False, "tablet": False,
               "audio": {"device": "sgi-mace", "output": True, "input": True}},
    "origin350": {"usb": False, "tablet": False},
    "onyx350": {"usb": True, "tablet": False},
    "onyx4": {"usb": False, "tablet": False},
    "tezro": {"usb": False, "tablet": False},
    "altix330": {"usb": False, "tablet": False},
    "altix350": {"usb": False, "tablet": False},
    "magnum": {"usb": False, "tablet": False},
    "altix3000": {"usb": False, "tablet": False},
    "altix4700": {"usb": False, "tablet": False},
    "prism": {"usb": False, "tablet": False},
    "indigo-r4000": {"usb": False, "tablet": False},
    "indigo-r3000": {"usb": False, "tablet": False},
}

# The machines that get user networking when the launcher's sockets are
# private, which the app used to decide by product name.
PRIVATE_USER_NETWORK = frozenset({"octane", "octane2"})

_ICOUNT_SHIFTS = list(range(11))


def check_clock_record(machine_name: str, record: dict) -> None:
    """Refuse a default-icount-sleep that is not a bool or that is true
    without a default shift the machine can run with."""
    sleep = record.get("default-icount-sleep", False)
    if not isinstance(sleep, bool):
        raise ValueError(f"{machine_name}: default-icount-sleep is not a bool")
    shift = record.get("default-icount-shift")
    if sleep and (shift is None or shift not in record["icount-shifts"]):
        raise ValueError(
            f"{machine_name}: default-icount-sleep needs a "
            "default-icount-shift the machine can run with")


def clock_record(machine_name: str) -> dict:
    """How a launch of @machine_name may choose the guest's time. The O2
    is accepted only at shift 3 (its identity chip and ec0 fail
    otherwise), so shift 3 is its default and only shift; counting may be
    off for the diagnostic that boots an installed disk without it. The
    Octane keeps the battery clock on the host's time unless asked. Every
    other machine's counted time runs on the virtual clock. The Altix 350
    runs without counting only, so it lists no shift, and so do the
    Altix 330, 3300, 4700 and the Prism. The Magnum lists none either but
    boots on either clock. Both Indigos default to shift 5 and real time
    (docs/system/mips/sgi/ip20.rst, sgi-ip20-clock; ip12.rst, sgi-ip12-clock).
    The O2 without counting also turns on timer-cpu-time, which its identity
    chip needs on a loaded host."""
    record = _clock_fields(machine_name)
    check_clock_record(machine_name, record)
    return record


def _clock_fields(machine_name: str) -> dict:
    if machine_name in ("altix330", "altix350", "altix3000", "altix4700",
                        "prism"):
        return {"icount-shifts": [], "icount-off": True,
                "default-rtc": "host", "rtc": ["host"],
                "vm-needs-icount": False}
    if machine_name == "magnum":
        return {"icount-shifts": [], "icount-off": True,
                "default-rtc": "host", "rtc": ["host", "vm"],
                "vm-needs-icount": False}
    if machine_name in ("indigo-r4000", "indigo-r3000"):
        return {"default-icount-shift": 5, "default-icount-sleep": True,
                "icount-shifts": [5], "icount-off": True,
                "default-rtc": "vm", "rtc": ["vm"],
                "vm-needs-icount": False}
    if machine_name in ("o2", "o2plus"):
        return {"default-icount-shift": 3, "icount-shifts": [3],
                "icount-off": True, "icount-off-setting": "timer-cpu-time",
                "default-rtc": "vm", "rtc": ["host", "vm"],
                "vm-needs-icount": False}
    return {"icount-shifts": list(_ICOUNT_SHIFTS), "icount-off": True,
            "default-rtc": ("host" if machine_name in ("octane", "octane2")
                            else "vm"),
            "rtc": ["host", "vm"], "vm-needs-icount": False}
