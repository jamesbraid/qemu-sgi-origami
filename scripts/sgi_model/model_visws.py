# SPDX-License-Identifier: BSD-3-Clause
"""Compile the fixed Visual Workstation populations without Scalable Node
topology."""
from .model_compile import CompileError
from .model_shared import num

# Product, its processor part, and the most processors and RAM it takes.
_PRODUCTS = {
    "visws320": ("pentium2", 2, 1024),
    "visws540": ("pentium3", 4, 2048),
}


def compile_visws(model: dict) -> dict:
    product = model["composition"]["product"]
    if product not in _PRODUCTS:
        raise CompileError("unsupported Visual Workstation product selection")
    part, cpus, ram_mib = _PRODUCTS[product]
    required = {
        "visws-board": product, "cpu0": part, "cobalt": "cobalt",
        "lithium": "lithium", "piix4": "piix4", "ide": "piix4-ide",
        "flash": "visws-flash", "ethernet": "i82557b",
    }
    inventory = {c["id"]: c.get("hardware_kind") for c in model["components"]}
    if inventory != required or len(model["components"]) != len(required):
        raise CompileError(
            f"{product} requires its fixed onboard component population")
    population = model["composition"]["population"]
    counts = [[n] for n in range(1, cpus + 1)]
    if (population.get("nodes") != 1 or
            population.get("memory_mib_per_node") != [128] or
            model["composition"]["topology"].get(
                "supported_cpu_populations") != counts):
        raise CompileError(f"{product} requires one node of 1 to {cpus} "
                           "processors and a default of 128 MiB")
    variant = next(v for p in model["processors"] if p["part"] == part
                   for v in p["variants"])
    emulation = model["machine"]["emulation"]
    payload = emulation["firmware_payload"]
    # RAM is any multiple of 128 MiB up to the board's limit.
    sizes = list(range(128, ram_mib + 1, 128))
    if emulation["emulator_constraints"]["accepted_bank_sizes_mib"] != sizes:
        raise CompileError(f"{product} accepts every multiple of 128 MiB "
                           f"up to {ram_mib}")
    node = {
        "id": "cobalt", "asic_kind": "COBALT",
        "cpu_slots": [{"interface": 0, "slot": 0, "assembly": {
            "id": part, "kind": part,
            "clock_hz": variant["clock_mhz"] * 1000000,
            "cache_mib": variant["cache_mib"]}}],
        "bank_mib": [128],
        "accepted_memory_mib": sizes,
        "flash": {"kind": "OPERATOR_PROM", "size": num(payload["size"])},
        "slave_role": False,
    }
    return {
        "name": product, "generation": "VISWS",
        "description": emulation["display_description"],
        "nodes": [node], "modules": [], "routers": [], "links": [],
        "crossbars": [], "xio_attachments": [], "xio_slots": [],
        "io_boards": [], "controllers": [], "console": 0, "junk_uart": -1,
        "supported_cpu_populations": counts,
        "node_populations": [{"nodes": [0], "routers": [], "cables": [],
            "xio_slots": [], "supported_cpu_populations": counts,
            "grade": "INFERRED"}],
    }
