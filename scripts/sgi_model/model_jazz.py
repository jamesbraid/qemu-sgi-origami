# SPDX-License-Identifier: BSD-3-Clause
"""Compile the fixed Magnum population without Scalable Node topology."""
from .model_compile import CompileError
from .model_shared import num


def compile_jazz(model: dict) -> dict:
    if model["composition"]["product"] != "magnum":
        raise CompileError("unsupported Jazz product selection")
    required = {
        "jazz-board": "jazz", "cpu0": "r4000", "rc4030": "rc4030",
        "esp": "esp", "nvram": "ds1225y", "rtc": "mc146818",
        "ethernet": "dp83932", "serial-a": "ns16550", "serial-b": "ns16550",
    }
    inventory = {c["id"]: c.get("hardware_kind") for c in model["components"]}
    if inventory != required or len(model["components"]) != len(required):
        raise CompileError(
            "Magnum requires its fixed onboard component population")
    population = model["composition"]["population"]
    if (population.get("nodes") != 1 or
            population.get("cpus_per_node") != [1] or
            population.get("memory_mib_per_node") != [128] or
            population.get("memory_bank_mib_per_node") != [[128]] or
            model["composition"]["topology"].get(
                "supported_cpu_populations") != [[1]]):
        raise CompileError("Magnum requires one node, one processor and a "
                           "default of 128 MiB")
    variant = next(v for part in model["processors"]
                   if part["part"] == "r4000" for v in part["variants"])
    clock, cache = variant["clock_mhz"], variant["cache_mib"]
    emulation = model["machine"]["emulation"]
    payload = emulation["firmware_payload"]
    processor = {"id": f"r4000-{clock}mhz", "kind": "R4000",
                 "clock_hz": clock * 1000000, "cache_mib": cache}
    sizes = sorted(emulation["emulator_constraints"]["accepted_bank_sizes_mib"])
    if 128 not in sizes:
        raise CompileError("Magnum's default 128 MiB must be an accepted size")
    node = {
        "id": "rc4030", "asic_kind": "RC4030",
        "cpu_slots": [{"interface": 0, "slot": 0, "assembly": processor}],
        "bank_mib": list(population["memory_bank_mib_per_node"][0]),
        "accepted_memory_mib": sizes,
        "flash": {"kind": "OPERATOR_PROM", "size": num(payload["size"])},
        "slave_role": False,
    }
    return {
        "name": model["composition"]["product"], "generation": "JAZZ",
        "description": emulation["display_description"],
        "nodes": [node], "modules": [], "routers": [], "links": [],
        "crossbars": [], "xio_attachments": [], "xio_slots": [],
        "io_boards": [], "controllers": [], "console": 0, "junk_uart": -1,
        "scsi_hbas": [c["hardware_kind"] for c in model["components"]
                      if c["kind"] == "storage-hba"],
        "supported_cpu_populations": [[1]],
        "node_populations": [{"nodes": [0], "routers": [], "cables": [],
            "xio_slots": [], "supported_cpu_populations": [[1]],
            "grade": "INFERRED"}],
    }
