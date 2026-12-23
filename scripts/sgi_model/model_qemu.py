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
from .model_graphics import check_catalogue
from .catalogue import CATALOGUE_DIR
from .model_emit import render_catalogue
from .model_io import input_tree_digest, read_disk_cache, write_disk_cache
from .model_shared import install_generated_outputs

from .modules import MODULE_TYPES
from .registry import MACHINES
from .model_validation import load_checked_system_models, discover_model_paths

_DEFAULT_LOAD_CHECKED = load_checked_system_models

def _check_unique_names(topologies: list[dict]) -> None:
    """Require every topology to have a name of its own.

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


def catalogue_sources() -> set[str]:
    """The name of every configuration the catalogue is made from."""
    return ({source for spec in MACHINES.values()
             for source in spec.get("builds", ())}
            | {source for kind in MODULE_TYPES
               for source, _ids in kind["from"]})


def compile_topologies(model_root: pathlib.Path) -> dict[str, dict]:
    """Every configuration the catalogue is made from, compiled, by name."""
    wanted = catalogue_sources()
    compiled = [
        compile_model(model) for _path, model in load_checked_system_models(
            discover_model_paths(model_root), model_root=model_root)
        if model["machine"].get("model_role") == "emulation-target"
        and model["machine"].get("emulation", {}).get("lifecycle")
        == "implemented"]
    found = {topology["name"] for topology in compiled}
    if found != wanted:
        raise ValueError(f"no model of {sorted(wanted - found)}, and nothing "
                         f"uses {sorted(found - wanted)}")
    _check_unique_names(compiled)
    _check_processor_ids(compiled)
    check_catalogue(compiled)
    return {topology["name"]: topology for topology in compiled}


def render_qemu_inputs(model_root: pathlib.Path) -> dict[str, str]:
    """Render the complete catalogue, by path in the tree."""
    cache_key = None
    if (load_checked_system_models is _DEFAULT_LOAD_CHECKED
            and os.environ.get("SGI_MODEL_CACHE_DIR")):
        cache_key = input_tree_digest(model_root)
        cached = read_disk_cache("qemu-inputs", cache_key)
        if isinstance(cached, dict):
            return cached
    outputs = render_catalogue(compile_topologies(model_root))
    if cache_key is not None:
        write_disk_cache("qemu-inputs", cache_key, outputs)
    return outputs


def generate_qemu_inputs(model_root: pathlib.Path, tree: pathlib.Path
                         ) -> list[pathlib.Path]:
    """Install a complete export, retaining unchanged file timestamps, and
    remove the file of anything the models no longer have."""
    outputs = [(tree / path, text)
               for path, text in render_qemu_inputs(model_root).items()]
    install_generated_outputs(outputs)
    paths = [path for path, _text in outputs]
    for stale in set((tree / CATALOGUE_DIR).rglob("*.json")) - set(paths):
        stale.unlink()
    return paths
