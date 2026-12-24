# SPDX-License-Identifier: BSD-3-Clause

"""The machine types and what each is built from."""

# The modules the Origin 3000 family is assembled from: any of its machines
# takes any of them.
_ORIGIN3000_MODULES = [
    "c-brick", "cx-brick", "i-brick", "ix-brick", "p-brick", "px-brick",
    "x-brick", "v-brick", "n-brick", "g-brick", "r-brick", "r-brick-six-port",
    "metarouter", "repeat-router"]
# How many processors each node board may have; one with none adds memory.
_CBRICK_CPUS = [4, 2, 0]
_CXBRICK_CPUS = [4, 0]

# Every machine type: its fixed "builds", in the order QEMU tries them, or its
# modules and the configurations their node boards come from ("nodes-from").
MACHINES = {
    "fuel": {"family": "fuel", "description": "SGI Fuel (IP34)",
             "builds": ["fuel"]},
    "indigo": {"family": "indigo",
               "description": "SGI Indigo: R4000 (IP20) or R3000 (IP12)",
               "builds": ["indigo-ip20", "indigo-ip12"]},
    "o2": {"family": "o2", "description": "SGI O2 (IP32)", "builds": ["o2"]},
    "o2plus": {"family": "o2plus", "description": "SGI O2+ (IP32)",
               "builds": ["o2plus"]},
    "octane": {"family": "octane", "description": "SGI Octane (IP30)",
               "builds": ["octane"]},
    "octane2": {"family": "octane2", "description": "SGI Octane2 (IP30)",
                "builds": ["octane2"]},
    "origin200": {
        "family": "origin200", "description": "SGI Origin 200 (IP29)",
        "nodes-from": ["origin200-dual"], "cpus": [2, 1],
        "modules": ["origin200-module", "origin200-gigachannel-module",
                    "origin200-gigachannel-loopback-module"]},
    "origin2000-deskside": {
        "family": "origin2000",
        "description": "SGI Origin 2000 deskside (IP27)",
        "builds": ["origin2000-deskside"], "modules": ["origin2000"]},
    "origin2000-rack": {
        "family": "origin2000",
        "description": "SGI Origin 2000 rack (IP27)",
        "builds": ["origin2000-rack"], "modules": ["origin2000"],
        "max-modules": 8},
    "onyx2-deskside": {
        "family": "onyx2", "description": "SGI Onyx2 deskside (IP27), one "
                                          "InfiniteReality pipe",
        "builds": ["onyx2-deskside"], "modules": ["onyx2"]},
    "onyx2-rack": {
        "family": "onyx2", "description": "SGI Onyx2 rack (IP27), one "
                                          "InfiniteReality pipe",
        "builds": ["onyx2-rack"], "modules": ["onyx2"],
        "max-modules": 8},
    "origin300": {
        "family": "origin300", "description": "SGI Origin 300 (IP45)",
        "nodes-from": ["origin300-two-chassis"], "cpus": [4, 2],
        "modules": ["origin300-module", "numalink-module",
                    "pci-expansion-module"]},
    "origin3200": {
        "family": "origin3000", "description": "SGI Origin 3200 (IP35)",
        "nodes-from": ["origin3200"], "cpus": _CBRICK_CPUS,
        "modules": _ORIGIN3000_MODULES},
    "origin3400": {
        "family": "origin3000", "description": "SGI Origin 3400 (IP35)",
        "nodes-from": ["origin3200"], "cpus": _CBRICK_CPUS,
        "modules": _ORIGIN3000_MODULES},
    "origin3800": {
        "family": "origin3000", "description": "SGI Origin 3800 (IP35)",
        "nodes-from": ["origin3200"], "cpus": _CBRICK_CPUS,
        "modules": _ORIGIN3000_MODULES},
    "origin3900": {
        "family": "origin3000",
        "description": "SGI Origin 3900 (IP53 and IP59)",
        "nodes-from": ["origin3900-ip53", "origin3900-ip59"],
        "cpus": _CXBRICK_CPUS, "modules": _ORIGIN3000_MODULES},
    "onyx3000": {
        "family": "origin3000",
        "description": "SGI Onyx 3000 (IP35), a V-brick",
        "nodes-from": ["origin3200"], "cpus": _CBRICK_CPUS,
        "modules": _ORIGIN3000_MODULES},
    "onyx3400": {
        "family": "origin3000",
        "description": "SGI Onyx 3400 (IP35), two InfiniteReality3 pipes",
        "nodes-from": ["origin3200"], "cpus": _CBRICK_CPUS,
        "modules": _ORIGIN3000_MODULES},
    "origin350": {
        "family": "origin350", "description": "SGI Origin 350 (IP53 and IP59)",
        "builds": ["origin350-ip53", "origin350-ip59"],
        "modules": ["origin350", "numalink-module"], "max-modules": 9},
    "onyx350": {
        "family": "onyx350", "description": "SGI Onyx 350 (IP53 and IP59)",
        "builds": ["onyx350-ip53", "onyx350-ip59"],
        "modules": ["onyx350", "numalink-module"], "max-modules": 9},
    "onyx4": {"family": "onyx4", "description": "SGI Onyx4 (IP59)",
              "builds": ["onyx4"], "modules": ["onyx4"]},
    "onyx4-g2": {
        "family": "onyx4",
        "description": "SGI Onyx4 (IP59) with a G2 graphics brick",
        "builds": ["onyx4-g2"]},
    # The two- and four-processor board is the one it has unless asked.
    "tezro": {
        "family": "tezro", "description": "SGI Tezro tower (IP53 and IP59)",
        "builds": ["tezro-ip53", "tezro-one-processor", "tezro-ip59"],
        "modules": ["tezro"]},
    "tezro-rack": {
        "family": "tezro", "description": "SGI Tezro rack (IP53 and IP59)",
        "builds": ["tezro-rack-ip53", "tezro-rack-ip59"],
        "modules": ["tezro"]},
    "altix330": {"family": "altix330", "description": "SGI Altix 330 (IP67)",
                 "builds": ["altix330"]},
    "altix350": {
        "family": "altix350", "description": "SGI Altix 350 (IP57)",
        "nodes-from": ["altix350-single-plane"], "cpus": [2, 1],
        "modules": ["altix350-module", "altix350-router"]},
    "altix3000": {
        "family": "altix3000",
        "description": "SGI Altix 3300 (IP41), one C-brick and one IX-brick",
        "builds": ["altix3300"]},
    "prism": {
        "family": "prism", "description": "SGI Prism, a base module and an "
                                          "XG2N graphics module",
        "builds": ["prism-power"]},
    "magnum": {"family": "magnum",
               "description": "MIPS Magnum R4000 (Jazz)",
               "builds": ["magnum"]},
}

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
    "indigo": ("indigo-ip20", "indigo-ip12"),
}

# Authored reference compositions are useful for comparing product topology,
# but their unresolved hardware inputs keep them out of the runtime catalogue.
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


# What the guest's host id derives from, by machine family: the system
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
    "indigo": "address",
}

# The machines with an OHCI controller to put a keyboard and mouse on, read
# off each machine's device tree.
USB_INPUT = frozenset({"fuel", "origin300", "origin3000", "onyx350"})

_OCTANE_AUDIO = {"device": "sgi-rad1-octane", "output": True, "input": True}
_O2_AUDIO = {"device": "sgi-mace", "output": True, "input": True}
# The audio device, whether it plays and captures, and the board product
# that fits it where the machine does not always have it.
AUDIO = {
    "origin2000": {"device": "sgi-rad1-audio", "output": True,
                   "input": True, "requires-product": "io6g"},
    "onyx2": {"device": "sgi-rad1-audio", "output": True, "input": True},
    "octane": _OCTANE_AUDIO, "octane2": _OCTANE_AUDIO,
    "o2": _O2_AUDIO, "o2plus": _O2_AUDIO,
}

# The qemu-system-<target> that runs each generation, where not mips64. The
# Jazz PROM is little-endian and faults on mips64.
EMULATOR_TARGETS = {"IA64": "ia64", "JAZZ": "mips64el"}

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
    Altix 330, 3300, 4700 and the Prism. The Magnum and both Indigos list none
    either but boot on either clock
    (docs/system/mips/sgi/ip20.rst, sgi-ip20-clock; ip12.rst, sgi-ip12-clock).
    Both O2s default to real time (ip32.rst, sgi-ip32-clock).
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
    if machine_name in ("magnum", "indigo"):
        return {"icount-shifts": [], "icount-off": True,
                "default-rtc": "host", "rtc": ["host", "vm"],
                "vm-needs-icount": False}
    if machine_name in ("o2", "o2plus"):
        return {"default-icount-shift": 3, "default-icount-sleep": True,
                "icount-shifts": [3],
                "icount-off": True, "icount-off-setting": "timer-cpu-time",
                "default-rtc": "vm", "rtc": ["host", "vm"],
                "vm-needs-icount": False}
    return {"icount-shifts": list(_ICOUNT_SHIFTS), "icount-off": True,
            "default-rtc": ("host" if machine_name in ("octane", "octane2")
                            else "vm"),
            "rtc": ["host", "vm"], "vm-needs-icount": False}
