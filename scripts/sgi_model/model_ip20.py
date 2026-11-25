# SPDX-License-Identifier: BSD-3-Clause
"""Compile the fixed Indigo R4000 population without Scalable Node topology."""
import copy

from . import model_graphics
from .model_compile import CompileError
from .model_shared import num


def compile_ip20(model: dict) -> dict:
    if model["composition"]["product"] != "indigo-r4000":
        raise CompileError("unsupported IP20 product selection")
    required = {
        "ip20-board": "ip20", "cpu0": "r4000", "mc": "mc", "hpc1": "hpc1",
        "int2": "int2", "scc": "z85c30", "rtc": "dp8573a", "scsi": "wd33c93",
    }
    inventory = {c["id"]: c.get("hardware_kind") for c in model["components"]}
    if inventory != required or len(model["components"]) != len(required):
        raise CompileError("Indigo requires its fixed board population")
    population = model["composition"]["population"]
    if (population.get("nodes") != 1 or
            population.get("cpus_per_node") != [1] or
            population.get("dimms_per_node") != [4] or
            population.get("memory_mib_per_node") != [32] or
            population.get("memory_bank_mib_per_node") != [[32, 0, 0]] or
            model["composition"]["topology"].get(
                "supported_cpu_populations") != [[1]]):
        raise CompileError("Indigo requires one processor and one bank "
                           "of four SIMMs")
    variant = next(v for part in model["processors"]
                   if part["part"] == "r4000" for v in part["variants"])
    clock, cache = variant["clock_mhz"], variant["cache_mib"]
    payload = model["machine"]["emulation"]["firmware_payload"]
    processor = {"id": f"r4000-{clock}-{cache}m", "kind": "R4000",
                 "clock_hz": clock * 1000000, "cache_mib": cache}
    node = {
        "id": "mc", "asic_kind": "MC",
        "cpu_slots": [{"interface": 0, "slot": 0, "assembly": processor}],
        "bank_mib": list(population["memory_bank_mib_per_node"][0]),
        "accepted_memory_mib": [4, 8, 16, 32, 64, 128],
        "flash": {"kind": "OPERATOR_PROM", "size": num(payload["size"])},
        "slave_role": False,
    }
    topology = {
        "name": model["composition"]["product"], "generation": "IP20",
        "description": model["machine"]["emulation"]["display_description"],
        "nodes": [node], "modules": [], "routers": [], "links": [],
        "crossbars": [], "xio_attachments": [], "xio_slots": [],
        "io_boards": [], "controllers": [], "console": 0, "junk_uart": -1,
        "supported_cpu_populations": [[1]],
        "node_populations": [{"nodes": [0], "routers": [], "cables": [],
            "xio_slots": [], "supported_cpu_populations": [[1]],
            "grade": "INFERRED"}],
    }
    graphics = model["machine"].get("graphics")
    if graphics:
        topology["graphics"] = copy.deepcopy(graphics)
        model_graphics.attach_slot_requirements(topology)
    return topology
