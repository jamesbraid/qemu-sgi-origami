# SPDX-License-Identifier: BSD-3-Clause

"""Generate hw/mips/sgi/catalogue from the implemented machine profiles.

QEMU embeds the files at build time and parses them into the types
`qapi/sgi-machines.json` and `qapi/sgi-topologies.json` declare.
"""

from __future__ import annotations

import json
import os
import pathlib

from .model_compile import compile_model
from .model_graphics import check_board_requirements, check_catalogue
from .catalogue import CATALOGUE_DIR
from .model_emit import default_topology, render_catalogue
from .model_io import input_tree_digest, read_disk_cache, write_disk_cache
from .model_shared import install_generated_outputs

from .registry import (
    PRODUCTS_REQUIRING_EXPLICIT_TOPOLOGY, PRODUCT_MODELS, PRODUCT_NAMES,
)
from .model_validation import load_checked_system_models, discover_model_paths
from .system_model import is_default_variant

_DEFAULT_LOAD_CHECKED = load_checked_system_models

_MACHINE_NAMES = PRODUCT_NAMES


def _check_default_topology(topologies: list[dict], machine_names: dict[str, str],
                            product_models: dict[str, dict]) -> None:
    """Require an implicit default unless the product requires topology=.

    Products in PRODUCTS_REQUIRING_EXPLICIT_TOPOLOGY remain available, but
    have no implicit default and must name a topology.
    """
    by_machine: dict[str, list[str]] = {}
    for topology in topologies:
        by_machine.setdefault(machine_names[topology["name"]], []).append(topology["name"])
    for machine_name, names in by_machine.items():
        if machine_name in PRODUCTS_REQUIRING_EXPLICIT_TOPOLOGY:
            continue
        if machine_name in names or len(names) == 1:
            continue
        try:
            if default_topology(machine_name, product_models) in names:
                continue
        except ValueError:
            pass
        raise ValueError(
            f"'{machine_name}' compiles {len(names)} topologies "
            f"{sorted(names)} with none named for the product; the catalogue "
            "needs an explicit default"
        )


def _check_unique_names(topologies: list[dict]) -> None:
    """Require every topology to have a name of its own.

    A name selects one record and so one board; two records under one
    name would leave the selection to the CPU total.
    """
    seen: set[str] = set()
    for topology in topologies:
        if topology["name"] in seen:
            raise ValueError(
                f"topology name '{topology['name']}' names two records")
        seen.add(topology["name"])


def _check_processor_ids(topologies: list[dict]) -> None:
    """Require one R16000 id to name one processor everywhere.

    Launchers select a processor by its id, so two fitted
    processors that share an id must agree on every fact. Only the R16000
    is held to it so far: the Fuel's and the Origin 300's 500 MHz R14000
    share an id with different PRId revisions.
    """
    seen: dict[str, str] = {}
    # SN records, the ones that name a board, share processor ids.
    for topology in (item for item in topologies if "board" in item):
        # A processor option is selected by its id too.
        assemblies = [slot["assembly"] for node in topology["nodes"]
                      for slot in node["cpu_slots"]]
        assemblies += [option["assembly"]
                       for option in topology.get("processor_options", [])]
        for assembly in assemblies:
            if not assembly or assembly["kind"] != "R16000":
                continue
            facts = json.dumps(assembly, sort_keys=True)
            if seen.setdefault(assembly["id"], facts) != facts:
                raise ValueError(
                    f"processor id '{assembly['id']}' names two "
                    f"different processors (topology "
                    f"'{topology['name']}')")


def render_qemu_inputs(model_root: pathlib.Path, *,
                       machines: tuple[str, ...] = _MACHINE_NAMES) -> dict[str, str]:
    """Render the complete catalogue export for the selected machines,
    without inspecting a QEMU consumer.
    """
    unknown = set(machines) - set(_MACHINE_NAMES)
    if unknown or not machines:
        raise ValueError(f"unsupported QEMU machine selection: {sorted(unknown)}")
    cache_key = None
    if (load_checked_system_models is _DEFAULT_LOAD_CHECKED
            and os.environ.get("SGI_MODEL_CACHE_DIR")):
        cache_key = input_tree_digest(model_root, extra=sorted(machines))
        cached = read_disk_cache("qemu-inputs", cache_key)
        if isinstance(cached, dict):
            return cached
    checked = load_checked_system_models(
        discover_model_paths(model_root), model_root=model_root)

    topologies = []
    machine_names: dict[str, str] = {}
    source_models: list[dict] = []
    for _path, model in checked:
        machine = model["machine"]
        emulation = machine.get("emulation", {})
        machine_name = emulation.get("machine_name")
        if machine.get("model_role") != "emulation-target" or machine_name not in machines:
            continue
        # A planned target compiles but stays
        # out of the export until the emulator can build it; the catalogue
        # a QEMU tree adopts names only what that tree implements.
        if emulation.get("lifecycle") != "implemented":
            continue
        entry = compile_model(model)
        topologies.append(entry)
        machine_names[entry["name"]] = machine_name
        source_models.append(model)

    if not topologies:
        raise ValueError(f"no model profiles for QEMU machine selection: {sorted(machines)}")

    product_models = {
        name: next(model for _path, model in checked
                   if _path.stem == filename and is_default_variant(model))
        for name, filename in PRODUCT_MODELS.items()
    }
    _check_default_topology(topologies, machine_names, product_models)
    _check_unique_names(topologies)
    _check_processor_ids(topologies)
    check_catalogue(topologies)
    outputs = render_catalogue(source_models, product_models=product_models,
                               compiled=topologies)
    for topology in topologies:
        record = json.loads(
            outputs[f"{CATALOGUE_DIR}/{topology['name']}.json"])
        check_board_requirements(record["describe"])
    if cache_key is not None:
        write_disk_cache("qemu-inputs", cache_key, outputs)
    return outputs


def generate_qemu_inputs(model_root: pathlib.Path, tree: pathlib.Path, *,
                         machines: tuple[str, ...] = _MACHINE_NAMES) -> list[pathlib.Path]:
    """Install a complete export, retaining unchanged file timestamps, and
    remove the file of a topology the models no longer have."""
    outputs = [(tree / path, text) for path, text in
               render_qemu_inputs(model_root, machines=machines).items()]
    install_generated_outputs(outputs)
    paths = [path for path, _text in outputs]
    if set(machines) == set(_MACHINE_NAMES):
        for stale in set((tree / CATALOGUE_DIR).glob("*.json")) - set(paths):
            stale.unlink()
    return paths
