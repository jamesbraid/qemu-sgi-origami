# SPDX-License-Identifier: BSD-3-Clause
"""Compile the fixed O2 population without Scalable Node topology."""
from .model_compile import CompileError, _accepted_memory_mib
from .model_shared import num


def _processor(model: dict, part: str, clock: int, cache: int) -> dict:
    """One processor module's assembly, from its architecture variant."""
    variant = next((v for cpu in model["processors"] if cpu["part"] == part
                    for v in cpu["variants"] if v["clock_mhz"] == clock
                    and v["cache_mib"] == cache), None)
    if variant is None:
        raise CompileError(f"no catalogued {part} {clock} MHz/{cache} MiB variant")
    record = {"id": f"{part}-{clock}mhz-{cache}mb", "kind": part.upper(),
              "clock_hz": clock * 1000000, "cache_mib": cache}
    if part == "r5000":
        # The CPU takes its Config from EC and EP, which the machine
        # fits, and fixes the secondary cache at 1 MiB.
        if "reset_mode" in variant or "reset_mode_bits" in variant:
            raise CompileError("an r5000 variant carries no reset mode")
        if cache != 1:
            raise CompileError("the R5000 model has a 1 MiB secondary cache")
    elif "reset_mode_bits" not in variant:
        raise CompileError(f"the {part} variant carries no reset_mode_bits")
    else:
        record["mode_bits"] = num(variant["reset_mode_bits"])
    if part != "r10000":
        for field, key in (("prid", "processor_identification"),
                           ("fpu_prid", "fpu_identification")):
            if key not in variant:
                raise CompileError(f"the {part} variant carries no {key}")
            record[field] = num(variant[key])
    return record


def _accepted_memory(model: dict, banks: list[int]) -> list[int]:
    """Totals of equal banks: the largest size in up to every bank, a
    smaller size only as far as one large bank."""
    sizes = sorted(_accepted_memory_mib(model))
    if not sizes or sizes[-1] != banks[0]:
        raise CompileError(
            "O2 accepted_bank_sizes_mib must end with its default bank size")
    return sorted({sizes[-1] * n for n in range(1, len(banks) + 1)} |
                  {size * n for size in sizes[:-1]
                   for n in range(1, sizes[-1] // size)})


def compile_ip32(model: dict) -> dict:
    cpu = next((c for c in model["components"] if c["kind"] == "cpu"), {})
    part = cpu.get("hardware_kind")
    clock = cpu.get("identity", {}).get("clock_mhz")
    cache = cpu.get("identity", {}).get("cache_mib")
    if part not in ("r10000", "r12000"):
        raise CompileError("unsupported IP32 CPU module selection")
    required = {
        "ip32-board": "ip32", "cpu0": part, "crime": "crime",
        "mace": "mace", "gbe": "gbe", "aic0": "aic7880",
        "aic1": "aic7880", "rtc": "ds1685", "flash": "at29c040a",
        "phy": "ics1890", "serial-a": "ns16550", "serial-b": "ns16550",
        "ethernet": "mace-ethernet", "ps2": "mace-ps2", "audio": "mace-audio",
    }
    inventory = {c["id"]: c.get("hardware_kind")
                 for c in model["components"]}
    if inventory != required or len(model["components"]) != len(required):
        raise CompileError("O2 requires its fixed onboard component population")
    population = model["composition"]["population"]
    crimes = [c for c in model["components"] if c.get("hardware_kind") == "crime"]
    if (len(crimes) != 1 or
            population.get("nodes") != 1 or
            population.get("cpus_per_node") != [1] or
            population.get("dimms_per_node") != [8] or
            population.get("memory_mib_per_node") != [1024] or
            population.get("memory_bank_mib_per_node") != [[128] * 8] or
            model["composition"]["topology"].get("supported_cpu_populations") != [[1]]):
        raise CompileError("O2 requires its selected CPU module and eight 128 MiB banks")
    product = model["machine"]["emulation"]["machine_name"]
    processor = _processor(model, part, clock, cache)
    accepted = _accepted_memory(
        model, population["memory_bank_mib_per_node"][0])
    options = [{"assembly": _processor(model, o["part"], o["clock_mhz"],
                                       o["cache_mib"]),
                "accepted_memory_mib": accepted,
                "cpus_per_node": list(o["processors_per_node"])}
               for o in model["machine"].get("processor_options", [])]
    refusals = [{"slot": "cpu", "product": product,
                 "value": _processor(model, r["part"], r["clock_mhz"],
                                     r["cache_mib"])["id"],
                 "code": r["code"], "rating": r["rating"],
                 "source": " ".join(r["source"].split())}
                for r in model["machine"].get("processor_refusals", [])]
    if options and options[0]["assembly"] != processor:
        raise CompileError(
            "the first offered processor is not the node's default assembly")
    node = {
        "id": crimes[0]["id"],
        "asic_kind": "CRIME", "cpu_slots": [{"interface": 0, "slot": 0,
            "assembly": processor}],
        "bank_mib": list(population["memory_bank_mib_per_node"][0]),
        "accepted_memory_mib": accepted,
        "flash": {"kind": "OPERATOR_PROM", "size": 524288},
        "slave_role": False,
    }
    return {
        "name": model["composition"]["product"], "generation": "IP32",
        "description": model["machine"]["emulation"]["display_description"],
        "nodes": [node], "modules": [], "routers": [], "links": [],
        "crossbars": [], "xio_attachments": [], "xio_slots": [],
        "io_boards": [], "controllers": [], "console": 0, "junk_uart": -1,
        "supported_cpu_populations": [[1]],
        "node_populations": [{"nodes": [0], "routers": [], "cables": [],
            "xio_slots": [], "supported_cpu_populations": [[1]],
            "grade": "INFERRED"}],
        **({"processor_options": options} if options else {}),
        **({"part_refusals": refusals} if refusals else {}),
    }


def _cpu_part(assembly: dict) -> dict:
    """A processor module as a changeable part: its catalogue id, the
    short `PART-MHZ` name and a display name."""
    kind, mhz = assembly["kind"], assembly["clock_hz"] // 1000000
    return {"id": assembly["id"], "name": f"{kind.lower()}-{mhz}",
            "display-name": f"{kind} {mhz} MHz, "
                            f"{assembly['cache_mib']} MiB secondary cache"}


def offering_parts(model: dict, topology: dict, choice: dict) -> dict:
    """What one O2 or O2+ offering says about its parts: the base system,
    the parts it launches with, the slots a launch may change and the
    modules its product refuses. Every field is new and optional."""
    components = {c["id"]: c for c in model["components"]}
    banks = topology["nodes"][0]["bank_mib"]
    total = sum(banks)

    def part(component: dict) -> dict:
        return {"id": component["id"], "display-name": component["name"]}

    return {
        "product-name": model["machine"]["emulation"]["product_name"],
        "base-system": model["machine"]["board_ip"].lower(),
        "default-parts": {
            "cpu": _cpu_part(choice["assembly"]),
            "system-board": part(components["ip32-board"]),
            "graphics": part(components["gbe"]),
            "memory": {"id": f"{len(banks)}x{banks[0]}mib",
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
        **({"part-refusals": topology["part_refusals"]}
           if "part_refusals" in topology else {}),
    }
