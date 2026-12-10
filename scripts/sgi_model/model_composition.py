# SPDX-License-Identifier: BSD-3-Clause

"""Composition invariants: can this system model be built.

Population against capacity, slots against an ASIC's shape, cables between
real ports. `check_composition` is the one entry the resolver calls after a
model is fully resolved; the resolver also calls a few of these directly
mid-resolution, where a composition fact (the population's memory-bank
limits, a layer's component ids) is needed before the model is complete.
Each invariant is its own named function so either caller can reach the one
it needs. Model provenance is carried separately from these structural checks.
"""

from __future__ import annotations

import re
from typing import Any

from .exceptions import ResolutionError
from .model_io import copy_data
from .registry import TEZRO_RUNTIME_PRODUCTS, ip53_runtime_profile


EXCLUSION_FIELDS = {"match", "reason", "provenance", "sources", "evidence_gap"}
EXCLUSION_MATCH_FIELDS = {"id", "kind"}
IMPLEMENTATION_FIELDS = {
    "emulation", "modelled", "implementation_status", "implementation_sources",
}


def _fabric_topology(model: dict[str, Any]) -> str:
    """Classify the installed fabric from ASICs and attached endpoints."""
    components = model.get("components", [])
    if any(item.get("kind") == "router-asic" for item in components):
        return "router"
    by_id = {item.get("id"): item for item in components}
    buses = {item.get("id"): item for item in model.get("buses", [])}
    for connection_bus in {
        item.get("bus") for item in model.get("connections", [])
    }:
        if buses.get(connection_bus, {}).get("kind") != "fabric":
            continue
        endpoints = {
            item.get("component") for item in model.get("connections", [])
            if item.get("bus") == connection_bus
            and item.get("component") in by_id
        }
        if len(endpoints) > 1:
            return "direct-craylink"
    return "none"


def _node_counts(population: dict[str, Any], field: str, nodes: int) -> list[int] | None:
    values = population.get(field)
    if values is None:
        return None
    if not isinstance(values, list) or not all(isinstance(v, int) for v in values):
        raise ResolutionError(f"population {field} must be a list of integers")
    if len(values) != nodes:
        raise ResolutionError(
            f"population {field} has {len(values)} entries for {nodes} nodes"
        )
    return values


def _cpu_population_counts(entry: Any, label: str) -> tuple[list[int], bool]:
    if isinstance(entry, list) and all(isinstance(value, int) for value in entry):
        return entry, False
    if not isinstance(entry, dict):
        raise ResolutionError(f"{label} must be node counts or an unspecified orientation")

    counts = entry.get("node_counts")
    nodes = entry.get("nodes")
    total = entry.get("total_cpus")
    if not isinstance(counts, list) or not all(isinstance(value, int) for value in counts):
        raise ResolutionError(f"{label} node_counts must be integers")
    if nodes != len(counts):
        raise ResolutionError(
            f"{label} nodes {nodes} does not match {len(counts)} node_counts entries"
        )
    if total != sum(counts):
        raise ResolutionError(
            f"{label} total_cpus {total} does not match node_counts total {sum(counts)}"
        )
    return counts, True


def _selector_label(match: dict[str, str]) -> str:
    return ", ".join(
        f"{field}='{match[field]}'" for field in ("id", "kind") if field in match
    )


def validate_component_ids(model: dict[str, Any]) -> None:
    seen: set[str] = set()
    for component in model.get("components", []):
        cid = component.get("id")
        if not isinstance(cid, str):
            raise ResolutionError("installed component has no stable identifier")
        if cid in seen:
            raise ResolutionError(f"duplicate component id '{cid}'")
        seen.add(cid)


def validate_object_links(model: dict[str, Any]) -> set[str]:
    """Validate typed links without deriving them from fabric connectivity."""
    links = model.get("links", [])
    if not isinstance(links, list):
        raise ResolutionError("links must be a list")
    components = {item["id"]: item for item in model.get("components", [])}
    peers: dict[str, str] = {}
    clocks = []
    for index, link in enumerate(links):
        label = f"link {index}"
        if (not isinstance(link, dict) or
                set(link) != {"kind", "source", "target"}):
            raise ResolutionError(
                f"{label} must contain only kind, source, and target")
        if link["kind"] == "ioc4-clock":
            clocks.append(link)
            continue
        if link["kind"] != "l1-peer":
            raise ResolutionError(
                f"{label} has unsupported kind '{link['kind']}'")
        source, target = link["source"], link["target"]
        for ident in (source, target):
            if not isinstance(ident, str) or not ident:
                raise ResolutionError(
                    f"{label} requires non-empty source and target ids")
            if ident not in components:
                raise ResolutionError(
                    f"{label} has dangling endpoint '{ident}'")
            component = components[ident]
            controller = component.get("system_controller")
            if (component.get("kind") != "system-controller" or
                    not isinstance(controller, dict) or
                    controller.get("kind") != "l1"):
                raise ResolutionError(
                    f"{label} endpoint '{ident}' must be an L1 controller")
        if source == target:
            raise ResolutionError(f"L1 peer '{source}' cannot link to itself")
        if source in peers:
            raise ResolutionError(
                f"duplicate or competing L1 peer for '{source}'")
        peers[source] = target
    for source, target in peers.items():
        if peers.get(target) != source:
            raise ResolutionError(
                f"L1 peer '{source}' requires a reciprocal link")
    return validate_io9_clock_links({**model, "links": clocks})


def validate_io9_clock_links(model: dict[str, Any]) -> set[str]:
    """Validate typed timekeeper-to-IOC4 links and return their \
IO9 board IDs."""
    links = model.get("links")
    if links is None:
        return set()
    if not isinstance(links, list):
        raise ResolutionError("links must be a list")

    components = {
        component["id"]: component
        for component in model.get("components", [])
        if isinstance(component, dict) and isinstance(component.get("id"), str)
    }

    def io9_board(component: dict[str, Any]) -> dict[str, Any] | None:
        node = component
        seen: set[str] = set()
        while True:
            if node.get("kind") == "board":
                return node if node.get("hardware_kind") == "io9" else None
            ident = node.get("id")
            if ident in seen:
                raise ResolutionError(f"cyclic containment at '{ident}'")
            seen.add(ident)
            parent = components.get(node.get("parent"))
            if parent is None:
                return None
            node = parent

    linked_boards: set[str] = set()
    seen_links: set[tuple[str, str, str]] = set()
    for index, link in enumerate(links):
        label = f"link {index}"
        if not isinstance(link, dict) or set(link) != {"kind", "source", "target"}:
            raise ResolutionError(
                f"{label} must contain only kind, source, and target"
            )
        if link["kind"] != "ioc4-clock":
            raise ResolutionError(f"{label} has unsupported kind '{link['kind']}'")
        source_id, target_id = link["source"], link["target"]
        if (not isinstance(source_id, str) or not source_id or
                not isinstance(target_id, str) or not target_id):
            raise ResolutionError(f"{label} requires non-empty source and target ids")
        key = (link["kind"], source_id, target_id)
        if key in seen_links:
            raise ResolutionError(f"duplicate IOC4 clock link '{source_id}' to '{target_id}'")
        seen_links.add(key)
        source, target = components.get(source_id), components.get(target_id)
        if source is None or target is None:
            raise ResolutionError(
                f"{label} has dangling endpoint '{source_id if source is None else target_id}'"
            )
        if source.get("hardware_kind") not in {"ds1742", "ds1744"}:
            raise ResolutionError(
                f"IOC4 clock link '{source_id}' must source a " \
                "supported timekeeper"
            )
        if target.get("hardware_kind") != "ioc4":
            raise ResolutionError(
                f"IOC4 clock link '{target_id}' must target an IOC4"
            )
        source_board, target_board = io9_board(source), io9_board(target)
        if source_board is None or target_board is None:
            raise ResolutionError("IOC4 clock link endpoints must belong to an IO9 board")
        if source_board["id"] != target_board["id"]:
            raise ResolutionError("IOC4 clock link endpoints must belong to the same IO9 board")
        board_id = source_board["id"]
        if board_id in linked_boards:
            raise ResolutionError(
                f"IO9 board '{board_id}' has more than one IOC4 clock link"
            )
        linked_ioc4s = [
            component for component in components.values()
            if component.get("hardware_kind") == "ioc4"
            and (board := io9_board(component)) is not None
            and board["id"] == board_id
        ]
        if len(linked_ioc4s) != 1 or linked_ioc4s[0]["id"] != target_id:
            raise ResolutionError(
                f"IO9 board '{board_id}' clock link requires its one IOC4 component"
            )
        linked_boards.add(board_id)
    return linked_boards


def validate_population(product: dict[str, Any], assembly: dict[str, Any]) -> dict[str, Any]:
    product_id = product["id"]
    assembly_id = assembly["id"]
    topology = product.get("topology", {})
    population = product.get("population", {})
    capacity = assembly.get("capacity", {})
    if not all(isinstance(value, dict) for value in (topology, population, capacity)):
        raise ResolutionError("topology, population, and capacity must be mappings")

    nodes = population.get("nodes")
    minimum = topology.get("min_nodes")
    maximum = topology.get("max_nodes")
    if not isinstance(nodes, int) or nodes < 1:
        raise ResolutionError(f"product '{product_id}' population has invalid node count")
    if not isinstance(minimum, int) or not isinstance(maximum, int):
        raise ResolutionError(f"product '{product_id}' topology has no node limits")
    if nodes < minimum:
        raise ResolutionError(
            f"product '{product_id}' requires at least {minimum} nodes, got {nodes}"
        )
    if nodes > maximum:
        raise ResolutionError(
            f"product '{product_id}' permits at most {maximum} nodes, got {nodes}"
        )

    cpu_limit = capacity.get("cpu_slots_per_node")
    dimm_limit = capacity.get("dimm_slots_per_node")
    if not isinstance(cpu_limit, int) or not isinstance(dimm_limit, int):
        raise ResolutionError(f"assembly '{assembly_id}' has incomplete slot capacity")

    cpus = _node_counts(population, "cpus_per_node", nodes)
    dimms = _node_counts(population, "dimms_per_node", nodes)
    memory = _node_counts(population, "memory_mib_per_node", nodes)
    if cpus is None:
        raise ResolutionError(f"product '{product_id}' has no CPU population")
    for node, count in enumerate(cpus):
        if count < 0 or count > cpu_limit:
            raise ResolutionError(
                f"node {node} populates {count} CPUs, but assembly "
                f"'{assembly_id}' has {cpu_limit} slots"
            )
    # A product whose boards fit processors only in fixed counts, such as
    # the Cx-brick's IP53 board with none or four, lists them.
    choices = topology.get("node_cpu_counts")
    if choices is not None:
        if (not isinstance(choices, list) or not choices or
                not all(isinstance(value, int) and value >= 0
                        for value in choices)):
            raise ResolutionError(
                f"product '{product_id}' node_cpu_counts must be a non-empty "
                "list of counts")
        for node, count in enumerate(cpus):
            if count not in choices:
                allowed = " or ".join(str(value) for value in choices)
                raise ResolutionError(
                    f"node {node} populates {count} CPUs, but product "
                    f"'{product_id}' fits {allowed} per node")
        if not any(cpus):
            raise ResolutionError(
                f"product '{product_id}' population has no node with "
                "processors")
    if dimms is not None:
        for node, count in enumerate(dimms):
            if count < 0 or count > dimm_limit:
                raise ResolutionError(
                    f"node {node} populates {count} DIMMs, but assembly "
                    f"'{assembly_id}' has {dimm_limit} slots"
                )

    limits = {
        "nodes": maximum,
        "cpus_per_node": cpu_limit,
        "dimms_per_node": dimm_limit,
    }
    for field in (
            "main_memory_slots_per_node",
            "main_memory_dimm_positions_per_node",
            "directory_memory_slots_per_node"):
        if field in capacity:
            limits[field] = copy_data(capacity[field])
    for field in ("provenance", "sources", "evidence_gap"):
        if field in capacity:
            limits[field] = copy_data(capacity[field])

    bank_limit = capacity.get("memory_banks_per_node")
    bank_layouts = population.get("memory_bank_mib_per_node")
    # The bank rows an emulator built from this product would accept, when
    # the product narrows the board's range to one fit.
    accepted_rows = topology.get("supported_bank_mib_per_node")
    if accepted_rows is not None and (
            not isinstance(accepted_rows, list) or not accepted_rows or
            not all(isinstance(row, list) for row in accepted_rows) or
            bank_layouts is None):
        raise ResolutionError(
            f"product '{product_id}' supported_bank_mib_per_node needs a "
            "non-empty list of bank rows and a bank population to check"
        )
    if bank_layouts is not None:
        dimms_per_bank = capacity.get("dimms_per_bank")
        supported_dimms = capacity.get("supported_dimm_sizes_mib")
        supported = capacity.get("supported_bank_sizes_mib")
        if memory is None:
            raise ResolutionError(
                f"product '{product_id}' has no memory population"
            )
        if not isinstance(bank_limit, int) or bank_limit < 1:
            raise ResolutionError(
                f"assembly '{assembly_id}' has no memory-bank capacity"
            )
        if not isinstance(dimms_per_bank, int) or dimms_per_bank < 1:
            raise ResolutionError(
                f"assembly '{assembly_id}' has no DIMM-to-bank rule"
            )
        if (not isinstance(supported, list) or not supported or
                not all(isinstance(size, int) and size > 0
                        for size in supported)):
            raise ResolutionError(
                f"assembly '{assembly_id}' has no supported bank sizes"
            )
        if supported_dimms is not None:
            expected_banks = [size * dimms_per_bank for size in supported_dimms]
            if expected_banks != supported:
                raise ResolutionError(
                    f"assembly '{assembly_id}' DIMM and bank sizes disagree"
                )
        # Banks that share one DIMM pair: each pair is fitted whole, at one
        # size, or left empty.
        pair = capacity.get("banks_per_dimm_pair")
        if pair is not None and (
                not isinstance(pair, int) or pair < 1 or bank_limit % pair):
            raise ResolutionError(
                f"assembly '{assembly_id}' banks_per_dimm_pair must divide "
                f"its {bank_limit} memory banks"
            )
        if (not isinstance(bank_layouts, list) or
                len(bank_layouts) != nodes):
            raise ResolutionError(
                f"population memory_bank_mib_per_node has "
                f"{len(bank_layouts) if isinstance(bank_layouts, list) else 0} "
                f"entries for {nodes} nodes"
            )
        for node, banks in enumerate(bank_layouts):
            if (not isinstance(banks, list) or len(banks) != bank_limit or
                    not all(isinstance(size, int) and size >= 0
                            for size in banks)):
                raise ResolutionError(
                    f"node {node} must describe exactly {bank_limit} memory banks"
                )
            # Populated positions form one contiguous run, which need not
            # start at locational bank zero.
            positions = [index for index, size in enumerate(banks) if size != 0]
            if not positions or positions != list(
                    range(positions[0], positions[0] + len(positions))):
                raise ResolutionError(
                    f"node {node} memory banks must populate one contiguous run"
                )
            populated = [banks[index] for index in positions]
            invalid = [size for size in populated if size not in supported]
            if invalid:
                raise ResolutionError(
                    f"node {node} uses unsupported {invalid[0]} MiB memory bank"
                )
            if sum(populated) != memory[node]:
                raise ResolutionError(
                    f"node {node} bank sizes total {sum(populated)} MiB, "
                    f"but population declares {memory[node]} MiB"
                )
            if dimms is not None and len(populated) * dimms_per_bank != dimms[node]:
                raise ResolutionError(
                    f"node {node} bank population needs "
                    f"{len(populated) * dimms_per_bank} DIMMs, got {dimms[node]}"
                )
            if pair:
                for first in range(0, bank_limit, pair):
                    if len(set(banks[first:first + pair])) != 1:
                        raise ResolutionError(
                            f"node {node} banks {first} to {first + pair - 1} "
                            f"share DIMM pair {first // pair} and must be "
                            "fitted alike"
                        )
            if accepted_rows is not None and banks not in accepted_rows:
                raise ResolutionError(
                    f"product '{product_id}' does not support node {node} "
                    f"memory banks {banks}"
                )
        limits["memory_banks_per_node"] = bank_limit
        limits["supported_bank_sizes_mib"] = copy_data(supported)
        if pair:
            limits["banks_per_dimm_pair"] = pair

    return limits


SUPPORTED_PROCESSOR_FIELDS = {"part", "clock_mhz", "cache_mib"}


def validate_supported_processors(
        product_id: str, topology: dict[str, Any],
        components: list[Any]) -> None:
    """Refuse a fitted CPU outside the product's supported processors.

    `topology.supported_processors` narrows a product to the parts, clocks
    and caches an emulator built from it would accept, as
    `supported_cpu_populations` narrows the counts. Every CPU component
    must carry the identity cpu_selection attached, so this runs after
    module instances are merged.
    """
    supported = topology.get("supported_processors")
    if supported is None:
        return
    if (not isinstance(supported, list) or not supported or
            not all(isinstance(item, dict) and
                    set(item) == SUPPORTED_PROCESSOR_FIELDS
                    for item in supported)):
        raise ResolutionError(
            f"product '{product_id}' supported_processors entries must name "
            "part, clock_mhz and cache_mib")
    accepted = {(item["part"], item["clock_mhz"], item["cache_mib"])
                for item in supported}
    for component in components:
        if not isinstance(component, dict) or component.get("kind") != "cpu":
            continue
        identity = component.get("identity") or {}
        fitted = (component.get("hardware_kind"), identity.get("clock_mhz"),
                  identity.get("cache_mib"))
        if fitted not in accepted:
            raise ResolutionError(
                f"product '{product_id}' does not support CPU "
                f"'{component.get('id')}', {fitted[0]} at {fitted[1]} MHz "
                f"with {fitted[2]} MiB of cache")


COMPOSITION_RULE_FIELDS = {"counts", "exclusive", "requires", "provenance",
                           "sources", "notes"}


def validate_composition_rules(
        product_id: str, rules: Any, bricks: list[str]) -> None:
    """Check which bricks a product may combine.

    A brick is counted by the id of the module layer it was built from,
    once per instance, so the rules hold however the composition spells
    its prefixes. `counts` bounds a group of brick types and may require
    one type among the group, `exclusive` lists types that cannot appear
    together, and `requires` makes one type depend on another.

    Two limits. A rule may name a brick id that no module layer has, and
    counts zero of it, because the Origin 3200 and Onyx 3000 rules name
    P-, X-, G-, V- and N-bricks before their layers exist; a misspelled
    id in a max-only, exclusive or requires rule therefore passes
    silently. Only top-level module instances (and a composition's own
    module layer) are counted: a brick placed through a nested module
    instance is not.
    """
    if not isinstance(rules, dict):
        raise ResolutionError(
            f"product '{product_id}' composition_rules must be a mapping")
    unknown = sorted(set(rules) - COMPOSITION_RULE_FIELDS)
    if unknown:
        raise ResolutionError(
            f"product '{product_id}' composition_rules has unsupported field "
            f"'{unknown[0]}'")

    def names(value: Any) -> bool:
        return (isinstance(value, list) and
                all(isinstance(item, str) and item for item in value))

    present = {brick: bricks.count(brick) for brick in set(bricks)}
    for index, rule in enumerate(rules.get("counts", [])):
        label = f"product '{product_id}' count rule {index}"
        if (not isinstance(rule, dict) or not names(rule.get("bricks")) or
                not rule["bricks"]):
            raise ResolutionError(f"{label} names no bricks")
        if set(rule) - {"bricks", "min", "max", "require"}:
            raise ResolutionError(f"{label} has an unsupported field")
        minimum, maximum = rule.get("min", 0), rule.get("max")
        if (type(minimum) is not int or minimum < 0 or
                (maximum is not None and
                 (type(maximum) is not int or maximum < 0))):
            raise ResolutionError(f"{label} min and max must be counts")
        if maximum is not None and minimum > maximum:
            raise ResolutionError(
                f"{label} min {minimum} exceeds max {maximum}")
        required = rule.get("require")
        if required is not None and required not in rule["bricks"]:
            raise ResolutionError(
                f"{label} requires '{required}', which it does not count")
        group = ", ".join(rule["bricks"])
        count = sum(present.get(brick, 0) for brick in rule["bricks"])
        if count < minimum:
            raise ResolutionError(
                f"product '{product_id}' requires at least {minimum} of "
                f"{group}, got {count}")
        if maximum is not None and count > maximum:
            raise ResolutionError(
                f"product '{product_id}' allows at most {maximum} of {group}, "
                f"got {count}")
        if required is not None and not present.get(required):
            raise ResolutionError(
                f"product '{product_id}' requires at least one {required} "
                f"among its {group} bricks")
    for index, group in enumerate(rules.get("exclusive", [])):
        if not names(group) or len(set(group)) < 2:
            raise ResolutionError(
                f"product '{product_id}' exclusive rule {index} names fewer "
                "than two bricks")
        found = [brick for brick in group if brick in present]
        if len(found) > 1:
            raise ResolutionError(
                f"product '{product_id}' does not allow {found[0]} and "
                f"{found[1]} together")
    for index, rule in enumerate(rules.get("requires", [])):
        if (not isinstance(rule, dict) or set(rule) != {"brick", "with"} or
                not names([rule["brick"], rule["with"]])):
            raise ResolutionError(
                f"product '{product_id}' requires rule {index} names brick "
                "and with")
        if rule["brick"] in present and rule["with"] not in present:
            raise ResolutionError(
                f"product '{product_id}' allows {rule['brick']} only with "
                f"{rule['with']}")


def validate_model_cpu_populations(model: dict[str, Any]) -> None:
    composition = model.get("composition")
    if not isinstance(composition, dict):
        return
    topology = composition.get("topology", {})
    supported = topology.get("supported_cpu_populations")
    selected = composition.get("population", {}).get("cpus_per_node")
    if supported is None:
        role = model.get("machine", {}).get("model_role")
        if role != "reference" and isinstance(selected, list):
            raise ResolutionError(
                "supported_cpu_populations is required when a CPU population is selected"
            )
        return
    if not isinstance(supported, list) or not supported:
        raise ResolutionError("supported_cpu_populations must be a non-empty list")

    limits = composition.get("limits", {})
    node_limit = limits.get("nodes")
    cpu_limit = limits.get("cpus_per_node")
    min_nodes = topology.get("min_nodes")
    max_nodes = topology.get("max_nodes")
    if (isinstance(min_nodes, int) and isinstance(max_nodes, int) and
            min_nodes > max_nodes):
        raise ResolutionError(
            f"topology min_nodes {min_nodes} exceeds max_nodes {max_nodes}"
        )
    exact: set[tuple[int, ...]] = set()
    unoriented: set[tuple[int, ...]] = set()

    # A product whose node board is sold with none or four processors lists
    # zero among its counts; a population may then leave such a board empty,
    # but not every board (the console node runs the PROM).
    fits_none = 0 in (topology.get("node_cpu_counts") or [])

    def validate_counts(counts: list[int], label: str) -> None:
        if not counts or any(value < (0 if fits_none else 1)
                             for value in counts) or not any(counts):
            raise ResolutionError(f"{label} must populate at least one CPU per node")
        if isinstance(min_nodes, int) and len(counts) < min_nodes:
            raise ResolutionError(
                f"{label} uses {len(counts)} nodes, but the topology requires "
                f"at least {min_nodes}"
            )
        if isinstance(max_nodes, int) and len(counts) > max_nodes:
            raise ResolutionError(
                f"{label} uses {len(counts)} nodes, but the topology permits "
                f"at most {max_nodes}"
            )
        if isinstance(node_limit, int) and len(counts) > node_limit:
            raise ResolutionError(
                f"{label} uses {len(counts)} nodes, but the product permits {node_limit}"
            )
        for value in counts:
            if isinstance(cpu_limit, int) and value > cpu_limit:
                raise ResolutionError(
                    f"{label} node count {value} exceeds the {cpu_limit}-CPU assembly capacity"
                )

    for index, entry in enumerate(supported):
        label = f"supported CPU population {index}"
        counts, unspecified = _cpu_population_counts(entry, label)
        validate_counts(counts, label)
        key = tuple(sorted(counts)) if unspecified else tuple(counts)
        (unoriented if unspecified else exact).add(key)

    def is_supported(counts: list[int]) -> bool:
        return tuple(counts) in exact or tuple(sorted(counts)) in unoriented

    if isinstance(selected, list):
        validate_counts(selected, "selected CPU population")
        if not is_supported(selected):
            raise ResolutionError(f"selected CPU population {selected} is not supported")


def validate_model_memory_population(model: dict[str, Any]) -> None:
    composition = model.get("composition")
    if isinstance(composition, dict) and "population" in model:
        raise ResolutionError(
            "model cannot contain both root population and composition"
        )
    population = (composition or {}).get("population")
    role = model.get("machine", {}).get("model_role")
    if not isinstance(population, dict):
        if role == "emulation-target":
            raise ResolutionError(
                "emulation target requires a concrete fitted memory population"
            )
        raise ResolutionError(
            "strict model requires concrete or unknown fitted memory"
        )

    memory = population.get("memory_mib_per_node")
    fitted = population.get("fitted_memory")
    if memory is not None and fitted is not None:
        raise ResolutionError(
            "population cannot contain both concrete and unknown fitted memory"
        )
    if fitted is not None:
        for field in ("memory_bank_mib_per_node", "dimms_per_node"):
            if field in population:
                raise ResolutionError(
                    f"unknown fitted memory cannot include concrete {field}"
                )
    if memory is not None:
        if (not isinstance(memory, list) or
                not all(isinstance(value, int) for value in memory)):
            raise ResolutionError(
                "memory_mib_per_node must be a list of integer MiB values"
            )
        nodes = population.get("nodes")
        if isinstance(nodes, int) and len(memory) != nodes:
            raise ResolutionError(
                f"memory_mib_per_node has {len(memory)} entries for {nodes} nodes"
            )
        if any(value <= 0 for value in memory):
            raise ResolutionError(
                "memory_mib_per_node must contain positive MiB values"
            )
        return
    if fitted is not None:
        if role != "reference":
            raise ResolutionError(
                "emulation target requires a concrete fitted memory population"
            )
        return
    if role == "emulation-target":
        raise ResolutionError(
            "emulation target requires a concrete fitted memory population"
        )
    raise ResolutionError(
        "strict model requires concrete or unknown fitted memory"
    )


def validate_emulation_profile(model: dict[str, Any]) -> None:
    machine = model.get("machine")
    if not isinstance(machine, dict):
        return
    emulation = machine.get("emulation")
    if (machine.get("model_role") != "emulation-target" or
            not isinstance(emulation, dict)):
        return
    profile = emulation.get("profile")
    if not isinstance(profile, str) or not re.fullmatch(r"[a-z][a-z0-9-]*", profile):
        raise ResolutionError(
            "emulation target requires a profile identifier containing "
            "lowercase letters, digits and hyphens"
        )


def validate_direct_model_references(model: dict[str, Any]) -> None:
    validate_object_links(model)
    components = {
        component["id"]: component
        for component in model.get("components", [])
        if isinstance(component, dict) and isinstance(component.get("id"), str)
    }
    buses = {
        bus["id"]: bus
        for bus in model.get("buses", [])
        if isinstance(bus, dict) and isinstance(bus.get("id"), str)
    }
    supported_populations = (
        model.get("composition", {}).get("topology", {}).get(
            "supported_cpu_populations", []
        )
    )

    for component_id, component in components.items():
        optional = component.get("optional")
        if optional is None:
            continue
        if not supported_populations:
            continue
        node = optional.get("node")
        if not any(
                isinstance(population, list) and node < len(population)
                for population in supported_populations):
            raise ResolutionError(
                f"optional component '{component_id}' names node {node} outside "
                "every supported profile"
            )

    for bus_id, bus in buses.items():
        if "masters" in bus and bus.get("kind") != "i2c":
            raise ResolutionError("masters is supported only on I2C buses")
        if bus.get("kind") != "i2c":
            continue
        if "masters" in bus:
            if "master" in bus:
                raise ResolutionError(f"I2C bus '{bus_id}' declares both master and masters")
            declared = bus["masters"]
            if (not isinstance(declared, list) or not declared or
                    any(not isinstance(item, str) or not item for item in declared)):
                raise ResolutionError(f"I2C bus '{bus_id}' requires a nonempty master list")
            if len(set(declared)) != len(declared):
                raise ResolutionError(f"I2C bus '{bus_id}' masters must be unique")
        else:
            declared = [bus.get("master")]
        for master in declared:
            if master not in components:
                raise ResolutionError(f"I2C bus '{bus_id}' has unknown master '{master}'")
        attachments = [
            connection for connection in model.get("connections", [])
            if connection.get("bus") == bus_id
        ]
        seen = set()
        for connection in attachments:
            component = connection.get("component")
            if component in seen:
                raise ResolutionError(f"I2C bus '{bus_id}' has duplicate attachment '{component}'")
            seen.add(component)
            role = connection.get("role")
            if role not in {"master", "endpoint"}:
                raise ResolutionError(f"I2C bus '{bus_id}' has invalid attachment role '{role}'")
            if role == "master" and component not in declared:
                raise ResolutionError(f"I2C bus '{bus_id}' has undeclared master '{component}'")
            if role == "endpoint" and "i2c_address" not in connection:
                raise ResolutionError(f"I2C endpoint '{component}' has no address")
            if "i2c_address_count" in connection and "i2c_address" not in connection:
                raise ResolutionError(f"I2C attachment '{component}' has address count without address")
        for master in declared:
            if sum(connection.get("role") == "master" and
                   connection.get("component") == master for connection in attachments) != 1:
                raise ResolutionError(
                    f"I2C bus '{bus_id}' requires one connection for master '{master}'")
        endpoints = [connection for connection in attachments
                     if connection.get("role") == "endpoint" or "i2c_address" in connection]
        if not endpoints:
            raise ResolutionError(f"I2C bus '{bus_id}' has no endpoints")
        claimed: dict[int, str] = {}
        for connection in endpoints:
            component_id = connection.get("component")
            address = connection.get("i2c_address")
            if not isinstance(address, int) or isinstance(address, bool):
                raise ResolutionError(
                    f"I2C endpoint '{component_id}' has no address"
                )
            count = connection.get("i2c_address_count", 1)
            if (not isinstance(count, int) or isinstance(count, bool)
                    or count < 1 or address < 0 or address + count > 0x80):
                raise ResolutionError(
                    f"I2C endpoint '{component_id}' span exceeds 7-bit address "
                    "space"
                )
            for claimed_address in range(address, address + count):
                previous = claimed.get(claimed_address)
                if previous is not None:
                    raise ResolutionError(
                        f"I2C address {claimed_address:#x} on bus '{bus_id}' "
                        f"for '{component_id}' overlaps '{previous}'"
                    )
                claimed[claimed_address] = component_id


def validate_physical_slots(model: dict[str, Any]) -> None:
    validate_component_ids(model)
    components = {item["id"]: item for item in model.get("components", [])}
    slots: dict[tuple[str, str, int], str] = {}
    for cid, component in components.items():
        slot = component.get("physical_slot")
        if slot is None:
            continue
        if (component.get("kind") != "board" or not isinstance(slot, dict) or
                not {"kind", "number"} <= set(slot) <= {"kind", "number", "hub_slot_bits"} or
                slot.get("kind") not in ("node", "router", "io") or
                type(slot.get("number")) is not int or slot["number"] < 1):
            raise ResolutionError(f"component '{cid}' has an invalid physical slot")
        if "hub_slot_bits" in slot and (
                slot["kind"] != "node" or type(slot["hub_slot_bits"]) is not int or
                not 0 <= slot["hub_slot_bits"] <= 7):
            raise ResolutionError(
                f"component '{cid}' names Hub slot bits outside a node slot's 0 to 7")
        parent = components.get(component.get("parent"))
        seen = {cid}
        while parent is not None and parent.get("kind") != "module":
            if parent["id"] in seen:
                raise ResolutionError(f"component '{cid}' has cyclic containment")
            seen.add(parent["id"])
            parent = components.get(parent.get("parent"))
        if parent is None:
            raise ResolutionError(f"component '{cid}' physical slot has no module")
        key = (parent["id"], slot["kind"], slot["number"])
        if key in slots:
            raise ResolutionError(
                f"physical slot {key!r} is repeated by '{slots[key]}' and '{cid}'"
            )
        slots[key] = cid


def validate_connector_ports(model: dict[str, Any]) -> None:
    """A connector naming an XBridge port sits on that crossbar, once.

    The port is what an XIO cable reaching the connector meets, so it
    must belong to one crossbar and no other connector may claim it.
    """
    components = {item["id"]: item for item in model.get("components", [])}
    claimed: dict[tuple[str, int], str] = {}
    for cid, component in components.items():
        port = (component.get("connector") or {}).get("port")
        if port is None:
            continue
        parent = components.get(component.get("parent"), {})
        if parent.get("kind") != "crossbar":
            raise ResolutionError(
                f"connector '{cid}' names XBridge port {port:#x} but is not "
                "on a crossbar")
        key = (parent["id"], port)
        if key in claimed:
            raise ResolutionError(
                f"crossbar '{parent['id']}' port {port:#x} is named by "
                f"'{claimed[key]}' and '{cid}'")
        claimed[key] = cid


def validate_connector_population(model: dict[str, Any]) -> None:
    selections = model.get("composition", {}).get("connector_population", [])
    if not isinstance(selections, list):
        raise ResolutionError("connector_population must be a list")
    components = {item["id"]: item for item in model.get("components", [])}
    selected: set[str] = set()
    selections_by_id = {
        item.get("component"): item for item in selections
        if isinstance(item, dict)
        and isinstance(item.get("component"), str)
    }
    occupants: set[str] = set()
    buses: dict[str, set[str]] = {}
    for connection in model.get("connections", []):
        buses.setdefault(connection["component"], set()).add(connection["bus"])
    for selection in selections:
        required = {"component", "occupancy", "reason", "provenance", "sources"}
        if (not isinstance(selection, dict) or not required <= selection.keys() or
                selection.keys() - required - {"occupant", "peer"} or
                not isinstance(selection["component"], str) or
                selection["occupancy"] not in ("empty", "occupied", "cabled") or
                not isinstance(selection["reason"], str) or not selection["reason"] or
                not isinstance(selection["provenance"], str) or not selection["provenance"] or
                not isinstance(selection["sources"], list) or not selection["sources"] or
                any(not isinstance(source, str) or not source
                    for source in selection["sources"])):
            raise ResolutionError("connector_population has an invalid selection")
        cid = selection["component"]
        if cid in selected:
            raise ResolutionError(f"connector population '{cid}' is repeated")
        selected.add(cid)
        connector = components.get(cid)
        if connector is None:
            raise ResolutionError(f"connector population names unknown connector '{cid}'")
        if connector.get("kind") != "connector":
            raise ResolutionError(f"connector population '{cid}' is not a connector")
        occupancy = selection["occupancy"]
        known = connector["connector"]["occupancy"]
        if known != "opaque" and known != occupancy:
            raise ResolutionError(f"connector population '{cid}' conflicts with inventory")
        occupant = selection.get("occupant")
        if occupancy == "cabled":
            peer = selection.get("peer")
            target = components.get(peer) if isinstance(peer, str) else None
            reciprocal = (selections_by_id.get(peer, {})
                          if isinstance(peer, str) else {})
            if (occupant is not None or not isinstance(peer, str) or peer == cid
                    or target is None or target.get("kind") != "connector"
                    or target["connector"]["interface"]
                    != connector["connector"]["interface"]
                    or reciprocal.get("occupancy") != "cabled"
                    or reciprocal.get("peer") != cid):
                raise ResolutionError(
                    f"cabled connector '{cid}' needs a reciprocal "
                    "matching peer")
            shared = buses.get(cid, set()) & buses.get(peer, set())
            # A NUMAlink cable is a fabric bus of its own; an XIO cable is
            # the XIO bus both connectors sit on.
            if not any(bus["id"] in shared and (
                    (bus.get("kind") == "fabric"
                     and bus.get("link", {}).get("kind") == "cable")
                    or bus.get("kind") == "xio")
                       for bus in model.get("buses", [])):
                raise ResolutionError(
                    f"cabled connectors '{cid}' and '{peer}' share no "
                    "cable bus")
            continue
        if "peer" in selection:
            raise ResolutionError(
                f"connector '{cid}' peer requires cabled occupancy")
        if occupancy == "empty":
            if "occupant" in selection:
                raise ResolutionError(f"empty connector '{cid}' cannot name an occupant")
            continue
        if not isinstance(occupant, str) or not occupant:
            raise ResolutionError(f"occupied connector '{cid}' requires an occupant")
        if occupant not in components:
            raise ResolutionError(f"connector '{cid}' names unknown occupant '{occupant}'")
        if components[occupant].get("kind") not in {"board", "carrier", "module"}:
            raise ResolutionError(
                f"connector '{cid}' occupant '{occupant}' is not a board or module")
        if occupant in occupants:
            raise ResolutionError(f"connector occupant '{occupant}' is repeated")
        occupants.add(occupant)
        descendants = {occupant}
        while True:
            children = {item["id"] for item in components.values()
                        if item.get("parent") in descendants}
            if children <= descendants:
                break
            descendants.update(children)
        occupant_buses = set().union(*(buses.get(item, set()) for item in descendants))
        if not buses.get(cid, set()) & occupant_buses:
            raise ResolutionError(f"occupant '{occupant}' is not connected to '{cid}'")
    machine = model.get("machine", {})
    if (machine.get("model_role") == "emulation-target" and
            machine.get("emulation", {}).get("lifecycle") == "implemented" and
            _fabric_topology(model) == "router"):
        # An XIO cable resolves both of its ends: it names the connector and
        # the brick whose port it joins, so no population entry adds to it.
        cabled = {end for cable in model.get("xio_cables", [])
                  for end in cable.get("ends", [])}
        for cid, component in components.items():
            if (component.get("kind") == "connector" and
                    component["connector"]["occupancy"] == "opaque" and
                    cid not in selected and cid not in cabled):
                raise ResolutionError(f"implemented target has unresolved connector '{cid}'")


def validate_router_ports(model: dict[str, Any]) -> None:
    """A router's node-port rule holds for every cable fitted to it.

    A cable is a fabric bus a router reaches at a `fabric_port` and that
    something other than a connector also attaches to. When the router
    names `node_ports`, a node may sit only on one of them; a cable to
    another router may use any port.
    """
    components = {item["id"]: item for item in model.get("components", [])
                  if isinstance(item, dict) and "id" in item}
    by_bus: dict[str, list[dict[str, Any]]] = {}
    for connection in model.get("connections", []):
        if isinstance(connection, dict):
            by_bus.setdefault(connection.get("bus"), []).append(connection)
    for bus in model.get("buses", []):
        if not isinstance(bus, dict) or bus.get("kind") != "fabric":
            continue
        attachments = by_bus.get(bus.get("id"), [])
        far = [components.get(item.get("component"), {})
               for item in attachments]
        for attachment in attachments:
            router = components.get(attachment.get("component"), {})
            facts = router.get("router_asic")
            port = attachment.get("fabric_port")
            if not isinstance(facts, dict) or type(port) is not int:
                continue
            others = [item for item in far
                      if item is not router and item.get("kind") != "connector"]
            if not others:
                continue
            if port in facts.get("disabled_ports", ()):
                raise ResolutionError(
                    f"router '{router['id']}' port {port} is disabled and "
                    "takes no cable")
            node_ports = facts.get("node_ports")
            nodes = [item["id"] for item in others
                     if item.get("kind") == "node-asic"]
            if node_ports is not None and nodes and port not in node_ports:
                raise ResolutionError(
                    f"node '{nodes[0]}' is cabled to router '{router['id']}' "
                    f"port {port}; it takes a node only on ports "
                    f"{', '.join(str(item) for item in node_ports)}")


def validate_xio_cables(model: dict[str, Any]) -> None:
    """Each XIO cable joins two XIO connectors that share a bus.

    An end is a node II, a connector on a bus a node ASIC masters, a
    crossbar port, a connector naming its XBridge port, or a board's own
    connector. Two node IIs
    cannot be cabled together, and a connector takes one cable. The
    shared bus ties the cable to the graph the bus bindings built, so the
    two records cannot disagree about what is attached.
    """
    cables = model.get("xio_cables", [])
    if not isinstance(cables, list):
        raise ResolutionError("xio_cables must be a list")
    components = {item["id"]: item for item in model.get("components", [])}
    buses = {item["id"]: item for item in model.get("buses", [])}
    attached: dict[str, set[str]] = {}
    for connection in model.get("connections", []):
        bus = buses.get(connection.get("bus"), {})
        if bus.get("kind") == "xio":
            attached.setdefault(
                connection.get("component"), set()).add(bus["id"])
    seen: set[str] = set()
    carried: dict[str, str] = {}
    for cable in cables:
        if not isinstance(cable, dict) or not isinstance(cable.get("id"), str):
            raise ResolutionError("XIO cable requires an id")
        cid = cable["id"]
        if cid in seen:
            raise ResolutionError(f"duplicate XIO cable id '{cid}'")
        seen.add(cid)
        ends = cable.get("ends")
        if (not isinstance(ends, list) or len(ends) != 2 or
                not all(isinstance(end, str) for end in ends) or
                ends[0] == ends[1]):
            raise ResolutionError(
                f"XIO cable '{cid}' names exactly two connectors")
        kinds = []
        for end in ends:
            connector = components.get(end, {})
            if connector.get("kind") != "connector":
                raise ResolutionError(
                    f"XIO cable '{cid}' end '{end}' is not a connector")
            if "port" in connector["connector"]:
                kinds.append("crossbar")
            elif any(components.get(buses[bus].get("master"), {}).get("kind")
                     == "node-asic" for bus in attached.get(end, ())):
                kinds.append("node")
            elif components.get(connector.get("parent"), {}).get(
                    "kind") == "board":
                kinds.append("board")
            else:
                raise ResolutionError(
                    f"XIO cable '{cid}' end '{end}' is neither a node II, "
                    "a crossbar port nor a board's connector")
        if kinds == ["node", "node"]:
            raise ResolutionError(f"XIO cable '{cid}' joins two node IIs")
        for end in ends:
            if end in carried:
                raise ResolutionError(
                    f"connector '{end}' carries XIO cables '{carried[end]}' "
                    f"and '{cid}'")
            carried[end] = cid
        if not attached.get(ends[0], set()) & attached.get(ends[1], set()):
            raise ResolutionError(f"XIO cable '{cid}' ends share no XIO bus")


# The L1 brick-type characters a source establishes, by the board or brick
# that reports them. Every other brick's character is unknown until its own
# L1 contract supplies it, so a guessed letter cannot reach a guest.
ESTABLISHED_BRICK_TYPES = {"4": "IP45", "C": "IP35", "P": "P-brick",
                           "X": "X-brick", "#": "PX-brick", "=": "IX-brick"}


def validate_brick_types(model: dict[str, Any]) -> None:
    for component in model.get("components", []):
        if ("controller" in component and
                component.get("kind") != "module"):
            raise ResolutionError(
                f"component '{component['id']}' carries controller: "
                f"{component['controller']} but is not a module")
        if "brick_type" not in component:
            continue
        cid = component["id"]
        if component.get("kind") not in {"chassis", "module"}:
            raise ResolutionError(
                f"component '{cid}' carries brick_type but is not a chassis "
                "or module")
        letter = component["brick_type"]
        if letter not in ESTABLISHED_BRICK_TYPES:
            raise ResolutionError(
                f"component '{cid}' brick_type '{letter}' is not an "
                "established L1 brick type (4, C, P, X, # or =)")


def validate_synthetic_identities(model: dict[str, Any]) -> None:
    if _fabric_topology(model) != "router":
        return
    emulation = model.get("machine", {}).get("emulation", {})
    identities = emulation.get("synthetic_identities")
    if identities is None and emulation.get("lifecycle") != "implemented":
        return
    if not isinstance(identities, list):
        raise ResolutionError("routed target requires synthetic_identities")
    components = {item["id"]: item for item in model.get("components", [])}
    # A bridge-less XIO widget board that attaches to XIO directly
    # (XG, the InfiniteReality pipe's host interface, and HQ4, the SI
    # graphics board's; model_compile._XIO_WIDGET_KINDS draws the same line
    # for the same structural reason) is identity-bearing exactly as a
    # `pci-host-bridge` is: either is the one component an occupied
    # connector's XIO bus attaches to.
    required = {cid for cid, item in components.items()
                if item.get("kind") in {"node-asic", "router-asic", "pci-host-bridge"}
                or item.get("hardware_kind") in {"ioc3", "xg", "hq4"}
                or (item.get("kind") == "bus-controller"
                    and item.get("hardware_kind") == "bedrock")}
    seen_components: set[str] = set()
    seen_serials: set[int] = set()
    for identity in identities:
        if (not isinstance(identity, dict) or
                set(identity) != {"component", "serial", "reason"} or
                not isinstance(identity["component"], str) or
                not isinstance(identity["reason"], str) or not identity["reason"].strip()):
            raise ResolutionError("invalid synthetic identity policy entry")
        cid = identity["component"]
        if cid not in components:
            raise ResolutionError(f"synthetic identity names unknown component '{cid}'")
        if cid not in required:
            raise ResolutionError(f"component '{cid}' is not identity-bearing")
        if cid in seen_components:
            raise ResolutionError(f"synthetic identity has repeated component '{cid}'")
        seen_components.add(cid)
        literal = identity["serial"]
        if (not isinstance(literal, str) or
                not re.fullmatch(r"0x[0-9a-f]+(?:_[0-9a-f]+)*", literal)):
            raise ResolutionError(f"component '{cid}' serial must be a hexadecimal literal")
        serial = int(literal.replace("_", ""), 16)
        if not 0 < serial < 1 << 48:
            raise ResolutionError(f"component '{cid}' serial is outside the 48-bit range")
        if serial in seen_serials:
            raise ResolutionError(f"synthetic identity has repeated serial {literal}")
        seen_serials.add(serial)
    missing = required - seen_components
    if missing:
        raise ResolutionError(f"missing synthetic identity for '{sorted(missing)[0]}'")


def validate_unique_synthetic_serials(model: dict[str, Any]) -> None:
    """Refuse two components given one synthetic serial, on every fabric.

    The routed check above also refuses a repeat, but runs only on a routed
    fabric; a direct-cabled pair (two Origin 300 chassis, an Origin 3200's
    two C-bricks) must not repeat one either. A serial comes from an
    explicit synthetic identity or from a per-kind base and per-node stride.
    """
    emulation = model.get("machine", {}).get("emulation", {})
    owners: dict[int, str] = {}

    def claim(serial: int, owner: str) -> None:
        if serial in owners and owners[serial] != owner:
            raise ResolutionError(
                f"synthetic serial {serial:#x} is given to both "
                f"'{owners[serial]}' and '{owner}'")
        owners[serial] = owner

    for identity in emulation.get("synthetic_identities") or []:
        if not isinstance(identity, dict):
            continue
        literal = identity.get("serial")
        if (isinstance(literal, str) and
                re.fullmatch(r"0x[0-9a-f]+(?:_[0-9a-f]+)*", literal)):
            claim(int(literal.replace("_", ""), 16),
                  str(identity.get("component")))
    bases = emulation.get("synthetic_serials")
    nodes = sum(item.get("kind") == "node-asic"
                for item in model.get("components", []))
    if isinstance(bases, dict):
        for kind, entry in sorted(bases.items()):
            if not isinstance(entry, dict):
                continue
            base, stride = entry.get("base"), entry.get("per_node_stride")
            if not isinstance(stride, int):
                continue
            if isinstance(base, str):
                base = int(base.replace("_", ""), 16)
            if not isinstance(base, int):
                continue
            for node in range(max(nodes, 1)):
                claim(base + node * stride, f"{kind} of node {node}")


def validate_initial_module_numbers(model: dict[str, Any]) -> None:
    machine = model.get("machine", {})
    emulation = machine.get("emulation", {})
    # A planned Altix still numbers its modules: the catalogue compiles them.
    planned_altix = (machine.get("generation") == "IA64" and
                     machine.get("model_role") == "emulation-target")
    if (machine.get("model_role") != "emulation-target" or
            emulation.get("lifecycle") != "implemented") and not planned_altix:
        if "initial_module_numbers" in emulation:
            raise ResolutionError(
                "initial_module_numbers requires an implemented emulation target"
            )
        return
    policy = emulation.get("initial_module_numbers")
    # A routed target must select every module's number; a router-less one
    # (one Origin 2000 node board) still has a module and may select it.
    if policy is None and _fabric_topology(model) != "router":
        return
    if not isinstance(policy, list):
        raise ResolutionError("routed target requires initial_module_numbers")
    validate_component_ids(model)
    components = {item["id"]: item for item in model.get("components", [])}
    required = {cid for cid, item in components.items() if item.get("kind") == "module"}
    seen_components: set[str] = set()
    seen_numbers: set[int] = set()
    racked = emulation.get("rack_numbers") is not None
    for entry in policy:
        if (not isinstance(entry, dict) or set(entry) != {"component", "number", "reason"}
                or not isinstance(entry["component"], str)
                or not isinstance(entry["reason"], str) or not entry["reason"].strip()):
            raise ResolutionError("invalid initial module number entry")
        cid = entry["component"]
        if cid not in components:
            raise ResolutionError(f"initial module number names unknown component '{cid}'")
        if cid not in required:
            raise ResolutionError(f"initial module number component '{cid}' is not a module")
        if cid in seen_components:
            raise ResolutionError(f"initial module number has repeated component '{cid}'")
        number = entry["number"]
        if racked:
            # The bay is a rack-relative number: validate_rack_numbers
            # checks its range and its uniqueness within the rack.
            if type(number) is not int:
                raise ResolutionError(f"module '{cid}' bay must be an integer")
        else:
            if type(number) is not int or not 1 <= number <= 255:
                raise ResolutionError(
                    f"module '{cid}' number must be an integer from 1 "
                    "through 255")
            if number in seen_numbers:
                raise ResolutionError(
                    f"initial module identity has repeated number {number}")
            seen_numbers.add(number)
        seen_components.add(cid)
    missing = required - seen_components
    if missing:
        raise ResolutionError(
            f"initial_module_numbers missing module '{sorted(missing)[0]}'")
    if not racked:
        _validate_cx_router_numbers(components, policy)


def _validate_cx_router_numbers(components: dict[str, dict[str, Any]],
                                policy: list[dict[str, Any]]) -> None:
    """With no rack numbers the module number is the bay of rack 1."""
    claimed: dict[tuple[int, int], str] = {}
    for entry in policy:
        claimed[(1, entry["number"])] = entry["component"]
    for entry in policy:
        cid = entry["component"]
        if components[cid].get("name") == "Cx-brick":
            _claim_cx_boards(claimed, cid, (1, entry["number"]))


def _claim_cx_boards(claimed: dict[tuple[int, int], str], cid: str,
                     key: tuple[int, int]) -> None:
    """The stock PROM forms one module per Cx-brick node board, at the
    brick's bay plus the board's position, and refuses a repeated one; the
    router window shares the brick's own bay."""
    rack, bay = key
    for position in range(1, CX_BRICK_BOARDS):
        board = (rack, bay + position)
        if board[1] > 63:
            raise ResolutionError(
                f"module '{cid}' claims bay {board[1]}, past 63")
        if board in claimed:
            raise ResolutionError(
                f"modules '{claimed[board]}' and '{cid}' have repeated "
                f"number {board[1]}")
        claimed[board] = cid


# The rack numbers the PROM's module-identifier encoder accepts (Origin
# topologies datasheet, "Where the rack number lives and its range",
# established by a replay of the encoder; that datasheet section has not
# yet had an independent review):
# 001 to 008, 011 to 018, 021 to 028, 031 to 038, then 101 to 104, 111 to
# 114 and so on to 171 to 174.
VALID_RACK_NUMBERS = frozenset(
    [tens * 10 + unit for tens in range(4) for unit in range(1, 9)] +
    [100 + tens * 10 + unit for tens in range(8) for unit in range(1, 5)])

# The Origin 300 L1 package's `brick slot` accepts bays 1 to 39 (same
# datasheet section). Which L1 package an Origin 3800 uses is unknown.
MAX_RACK_BAY = 39

# An Origin 3800 compute rack holds only C- and R-bricks, up to eight C and
# three R, and an I/O rack (number 100 and up) only I-, P-, X- and D-bricks,
# eight at most. The compute and I/O rack rows
# come from the datasheet's R-brick and I-brick pages and its "Beyond one
# rack" section; the I-brick page's I/O-rack cabling facts and the
# "Beyond one rack" section have not yet had an independent review.
COMPUTE_RACK_BRICKS = frozenset("CR")
IO_RACK_BRICKS = frozenset("IPXD")
MAX_COMPUTE_RACK_C_BRICKS = 8
MAX_COMPUTE_RACK_R_BRICKS = 3
MAX_IO_RACK_BRICKS = 8

# A Cx-brick's node boards take its bay and the next three.
CX_BRICK_BOARDS = 4


def _brick_letter(component: dict[str, Any]) -> str | None:
    """The brick letter of a module: its L1 brick type where the model sets
    one, else the leading letter of a name like "R-brick"."""
    letter = component.get("brick_type")
    if isinstance(letter, str):
        return letter
    name = component.get("name")
    if isinstance(name, str) and re.fullmatch(r"[A-Z]-brick", name):
        return name[0]
    return None


def _numbered_rack(components: dict[str, dict[str, Any]],
                   racks: dict[str, int], module_id: str) -> str | None:
    """The nearest numbered chassis above a module, or None."""
    seen: set[str] = set()
    parent = components[module_id].get("parent")
    while (isinstance(parent, str) and parent in components and
           parent not in seen):
        seen.add(parent)
        if parent in racks:
            return parent
        parent = components[parent].get("parent")
    return None


def validate_rack_numbers(model: dict[str, Any]) -> None:
    """`machine.emulation.rack_numbers`, if present, numbers the rack
    chassis of an SN1 target.

    A module's rack is the number of its nearest numbered chassis ancestor.
    With racks numbered the bay (`initial_module_numbers`) must be 1 to 39
    and unique within its rack, every rack holds a module and every module
    sits in a numbered rack. An Origin 3800 adds per-rack composition rules.
    Without rack numbers nothing here applies and the module number rules
    stay as they are.
    """
    machine = model.get("machine", {})
    emulation = machine.get("emulation", {})
    entries = emulation.get("rack_numbers")
    if entries is None:
        return
    if (machine.get("model_role") != "emulation-target" or
            emulation.get("lifecycle") != "implemented"):
        raise ResolutionError(
            "rack_numbers requires an implemented emulation target")
    if machine.get("generation") != "SN1":
        raise ResolutionError("rack_numbers requires an SN1 target")
    if not emulation.get("l1_controllers"):
        raise ResolutionError(
            "rack_numbers requires a target whose bricks carry L1 controllers")
    if not isinstance(entries, list):
        raise ResolutionError("rack_numbers must be a list")
    bays = emulation.get("initial_module_numbers")
    if not isinstance(bays, list):
        raise ResolutionError("rack_numbers requires initial_module_numbers")
    validate_component_ids(model)
    components = {item["id"]: item for item in model.get("components", [])}
    racks: dict[str, int] = {}
    seen_numbers: set[int] = set()
    for entry in entries:
        if (not isinstance(entry, dict) or
                set(entry) != {"component", "number", "reason"} or
                not isinstance(entry["component"], str) or
                not isinstance(entry["reason"], str) or
                not entry["reason"].strip()):
            raise ResolutionError("invalid rack number entry")
        cid, number = entry["component"], entry["number"]
        if cid not in components:
            raise ResolutionError(
                f"rack number names unknown component '{cid}'")
        if components[cid].get("kind") != "chassis":
            raise ResolutionError(
                f"rack number component '{cid}' is not a chassis")
        if cid in racks:
            raise ResolutionError(f"rack number has repeated component '{cid}'")
        if type(number) is not int or number not in VALID_RACK_NUMBERS:
            raise ResolutionError(
                f"rack number {number} is not one the PROM encodes "
                "(001-008, 011-018, 021-028, 031-038, 101-104 to 171-174)")
        if number in seen_numbers:
            raise ResolutionError(f"rack number has repeated number {number}")
        racks[cid] = number
        seen_numbers.add(number)

    modules = {cid: item for cid, item in components.items()
               if item.get("kind") == "module"}
    bay_of = {entry["component"]: entry["number"]
              for entry in bays if isinstance(entry, dict)}
    rack_of: dict[str, str] = {}
    members: dict[str, list[str]] = {cid: [] for cid in racks}
    for mid in modules:
        rack = _numbered_rack(components, racks, mid)
        if rack is None:
            raise ResolutionError(f"module '{mid}' is not in a numbered rack")
        rack_of[mid] = rack
        members[rack].append(mid)
    for cid, held in members.items():
        if not held:
            raise ResolutionError(f"rack '{cid}' holds no module")

    claimed: dict[tuple[int, int], str] = {}
    for mid in modules:
        bay = bay_of.get(mid)
        if type(bay) is not int or not 1 <= bay <= MAX_RACK_BAY:
            raise ResolutionError(
                f"module '{mid}' bay must be an integer from 1 through "
                f"{MAX_RACK_BAY}")
        key = (racks[rack_of[mid]], bay)
        if key in claimed:
            raise ResolutionError(
                f"modules '{claimed[key]}' and '{mid}' have repeated "
                f"rack {key[0]} bay {key[1]}")
        claimed[key] = mid
    for mid in modules:
        if components[mid].get("name") == "Cx-brick":
            _claim_cx_boards(claimed, mid, (racks[rack_of[mid]], bay_of[mid]))

    profile = emulation.get("profile")
    if isinstance(profile, str) and (
            profile == "origin3800" or profile.startswith("origin3800-")):
        _validate_origin3800_rack_bricks(components, racks, members)


def _validate_origin3800_rack_bricks(
        components: dict[str, dict[str, Any]], racks: dict[str, int],
        members: dict[str, list[str]]) -> None:
    for cid, held in members.items():
        number = racks[cid]
        io_rack = number >= 100
        kind = "I/O rack" if io_rack else "compute rack"
        allowed = IO_RACK_BRICKS if io_rack else COMPUTE_RACK_BRICKS
        counts: dict[str, int] = {}
        for mid in held:
            letter = _brick_letter(components[mid])
            if letter is None:
                raise ResolutionError(
                    f"module '{mid}' in {kind} {number} has no brick letter "
                    "the Origin 3800 rack rules can place")
            if letter not in allowed:
                article = "an" if letter in "AEFHILMNORSX" else "a"
                raise ResolutionError(
                    f"{kind} {number} holds {article} {letter}-brick "
                    f"('{mid}')")
            counts[letter] = counts.get(letter, 0) + 1
        if io_rack:
            if len(held) > MAX_IO_RACK_BRICKS:
                raise ResolutionError(
                    f"{kind} {number} holds {len(held)} bricks, at most "
                    f"{MAX_IO_RACK_BRICKS}")
            continue
        if counts.get("C", 0) > MAX_COMPUTE_RACK_C_BRICKS:
            raise ResolutionError(
                f"{kind} {number} holds {counts['C']} C-bricks, at most "
                f"{MAX_COMPUTE_RACK_C_BRICKS}")
        if counts.get("R", 0) > MAX_COMPUTE_RACK_R_BRICKS:
            raise ResolutionError(
                f"{kind} {number} holds {counts['R']} R-bricks, at most "
                f"{MAX_COMPUTE_RACK_R_BRICKS}")


def validate_hub_ni_revision_overrides(model: dict[str, Any]) -> None:
    """`machine.emulation.hub_ni_revision_overrides`, if present, is sparse
    by design (unlike `synthetic_identities`'s exhaustive coverage): a
    product names only the Hubs whose `NI_STATUS_REV_ID` it needs to state
    explicitly, and every other Hub keeps the reusable node-board module's
    own authored value. See docs/system/mips/sgi/hardware/hub.rst.
    """
    emulation = model.get("machine", {}).get("emulation", {})
    overrides = emulation.get("hub_ni_revision_overrides")
    if overrides is None:
        return
    if not isinstance(overrides, list):
        raise ResolutionError("hub_ni_revision_overrides must be a list")
    components = {item["id"]: item for item in model.get("components", [])}
    seen: set[str] = set()
    for entry in overrides:
        if (not isinstance(entry, dict) or
                set(entry) != {"component", "ni_revision", "reason"} or
                not isinstance(entry["component"], str) or
                not isinstance(entry["reason"], str) or not entry["reason"].strip()):
            raise ResolutionError("invalid hub NI revision override entry")
        cid = entry["component"]
        if cid not in components:
            raise ResolutionError(f"hub NI revision override names unknown component '{cid}'")
        if components[cid].get("hardware_kind") != "hub":
            raise ResolutionError(f"component '{cid}' is not a Hub")
        if cid in seen:
            raise ResolutionError(f"hub NI revision override has repeated component '{cid}'")
        seen.add(cid)
        value = entry["ni_revision"]
        if type(value) is not int or not 0 <= value <= 15:
            raise ResolutionError(
                f"component '{cid}' ni_revision must be an integer from 0 through 15"
            )


def validate_system_timekeepers(model: dict[str, Any]) -> None:
    selected = model.get("machine", {}).get("emulation", {}).get(
        "system_timekeepers", {})
    components = {c["id"]: c for c in model.get("components", [])}
    generation = model["machine"].get("generation")
    for board, policy in selected.items():
        fitted = components.get(board, {})
        parent = components.get(fitted.get("parent"), {})
        if generation not in ("SN1", "IP30"):
            raise ResolutionError(
                "system Timekeeper selection requires a Bedrock or IP30 "
                "assembly")
        if fitted.get("kind") == "board":
            def within(component):
                seen = set()
                while component.get("parent") in components:
                    cid = component["parent"]
                    if cid == board:
                        return True
                    if cid in seen:
                        return False
                    seen.add(cid)
                    component = components[cid]
                return False
            # An IX-brick's PIC board keeps its clock beside its IOC4.
            wanted = ("ioc4" if fitted.get("hardware_kind") == "pic-outer"
                      else "ioc3")
            has_ioc3 = any(c.get("hardware_kind") == wanted and within(c)
                           for c in components.values())
        elif (fitted.get("kind") == "subfunction"
              and parent.get("kind") == "pci-host-bridge"):
            buses = {bus["id"] for bus in model.get("buses", [])
                     if bus.get("kind") == "pci" and bus.get("master") == board}
            has_ioc3 = any(
                connection.get("bus") in buses
                and components.get(connection.get("component"), {}).get(
                    "hardware_kind") == "ioc3"
                for connection in model.get("connections", []))
        else:
            raise ResolutionError(
                "system Timekeeper selection names no supported assembly "
                f"'{board}'")
        if not has_ioc3:
            raise ResolutionError(
                f"system Timekeeper board '{board}' has no fitted IOC3")
        if generation == "IP30":
            # The DS1685 keeps its own century, so it has no year base.
            supported = (policy.get("kind") == "ds1685"
                         and "year_base" not in policy
                         and policy.get("initial_ip27_fixture") is False)
        elif fitted.get("hardware_kind") == "pic-outer":
            supported = (policy.get("kind") == "ds1744"
                         and policy.get("year_base") == 1968
                         and policy.get("initial_ip27_fixture") is False)
        else:
            supported = (policy.get("kind") == "m48t35-compatible"
                         and type(policy.get("year_base")) is int
                         and policy["year_base"] == 1968
                         and policy.get("initial_ip27_fixture") is False)
        if not supported:
            raise ResolutionError("unsupported system Timekeeper policy")


def validate_initialization_policy(model: dict[str, Any]) -> None:
    """Validate configuration fields and their existing public input aliases."""
    emulation = model.get("machine", {}).get("emulation", {})
    product = model.get("composition", {}).get("product")
    recipe = model.get("machine", {}).get("harness", {}).get("smdk")
    if recipe is not None:
        fields = {"package_path", "tftp_mode", "diagnostic_mac_bootarg",
                  "requires_boot_flash", "requires_network_identity",
                  "discovery_prerequisites"}
        if not isinstance(recipe, dict) or set(recipe) != fields:
            raise ResolutionError(
                "sMDK recipe requires its complete launch policy")
        if (not isinstance(recipe["package_path"], str)
                or not recipe["package_path"].strip()):
            raise ResolutionError("sMDK recipe requires a package path")
        if (not isinstance(recipe["tftp_mode"], str)
                or recipe["tftp_mode"] not in {"fixed", "requested"}):
            raise ResolutionError("sMDK recipe requires a supported TFTP mode")
        for field in ("diagnostic_mac_bootarg", "requires_boot_flash",
                      "requires_network_identity"):
            if type(recipe[field]) is not bool:
                raise ResolutionError(f"sMDK recipe {field} must be boolean")
        names = recipe["discovery_prerequisites"]
        if (not isinstance(names, list)
                or any(not isinstance(name, str) or not name.strip()
                       for name in names)
                or len(names) != len(set(names))):
            raise ResolutionError(
                "sMDK discovery prerequisites must be unique diagnostic names")
    components = {c["id"]: c for c in model.get("components", [])}
    pic_profiles = emulation.get("pic_profiles", {})
    if not isinstance(pic_profiles, dict):
        raise ResolutionError("pic_profiles must be a component map")
    for cid, profile in pic_profiles.items():
        component = components.get(cid)
        if component is None:
            raise ResolutionError(
                f"pic_profiles names unknown component '{cid}'")
        if (component.get("kind") != "pci-host-bridge"
                or component.get("hardware_kind") != "pic"):
            raise ResolutionError(f"component '{cid}' is not a PIC host")
        expected = ip53_runtime_profile(model)
        experiment = (
            expected is not None
            and emulation.get("machine_name") == expected[0]
            and emulation.get("profile") == expected[1]
            and model.get("machine", {}).get("harness", {}).get(
                "launch_recipe") == "ip53-discovery"
        )
        tezro_profile = (
            product in TEZRO_RUNTIME_PRODUCTS
            and emulation.get("machine_name") == "tezro"
            and emulation.get("profile") == expected[1]
        )
        if profile != "pic-rev3-bedrock" and not (
                profile == "pic-rev3-bedrock-compat" and experiment):
            if not (profile == "pic-rev3-bedrock-tezro-compat"
                    and tezro_profile):
                raise ResolutionError(
                    "pic_profiles has unsupported profile "
                    f"'{profile}' for '{cid}'")
    allowed = {
        "bedrock_nodes": {"board_id_word", "board_id_mask",
                          "board_id_required_bits", "local_region",
                          "initiator_region", "installed_bank_mask"},
        "l1_controllers": {"reported_type", "revision", "mac_eeprom_input",
                           "profile", "node_board", "partition"},
        "io_boards": {"ioc3_subsystem_id", "mac_source"},
        "pci_function_revisions": {"revision"},
    }
    bindings = {
        ("l1_controllers", "mac_eeprom_input"): "fuel-mac-eeprom",
    }
    seen = set()

    def integer(value, maximum, label, minimum=0):
        if type(value) is not int or not minimum <= value <= maximum:
            raise ResolutionError(
                f"{label} must be an integer from {minimum} through {maximum}")

    def required(entry, field, label):
        # Machine properties only override; the catalogue owns the value.
        if field not in entry:
            raise ResolutionError(f"{label} requires a catalogue {field}")

    for section, fields in allowed.items():
        selected = emulation.get(section, {})
        if not isinstance(selected, dict):
            raise ResolutionError(f"{section} must be a component map")
        for cid, entry in selected.items():
            component = components.get(cid)
            if component is None:
                raise ResolutionError(
                    f"{section} names unknown component '{cid}'")
            if (not isinstance(entry, dict)
                    or set(entry) - fields - {
                        "provenance", "sources", "notes"}):
                raise ResolutionError(f"invalid {section} policy for '{cid}'")
            if (section == "bedrock_nodes"
                    and component.get("hardware_kind") != "bedrock"):
                raise ResolutionError(f"component '{cid}' is not a Bedrock")
            if (section == "l1_controllers"
                    and component.get("system_controller", {}).get(
                        "kind") != "l1"):
                raise ResolutionError(f"component '{cid}' is not an L1")
            if section == "io_boards":
                parent = components.get(component.get("parent"), {})
                if not (component.get("kind") == "board"
                        or (component.get("kind") == "subfunction"
                            and parent.get("kind") == "pci-host-bridge")):
                    raise ResolutionError(
                        f"component '{cid}' is not an I/O assembly")
            if (section == "pci_function_revisions"
                    and component.get("hardware_kind") not in {
                        "isp12160", "ioc3", "lucent-ohci",
                        "ioc4", "bcm5701"}):
                raise ResolutionError(
                    f"component '{cid}' is not a supported PCI part")
            for field, value in entry.items():
                expected = bindings.get((section, field))
                if expected is None:
                    continue
                if (not isinstance(value, dict)
                        or set(value) != {"option", "required"}
                        or value["option"] != expected
                        or type(value["required"]) is not bool):
                    raise ResolutionError(
                        f"'{cid}' {field} requires input alias '{expected}'")
                if expected in seen:
                    raise ResolutionError(
                        f"input alias '{expected}' has multiple owners")
                seen.add(expected)
            if section == "bedrock_nodes":
                required(entry, "board_id_word", f"'{cid}'")
                integer(entry["board_id_word"], (1 << 64) - 1,
                        f"'{cid}' board_id_word")
                if ("board_id_mask" in entry) != (
                        "board_id_required_bits" in entry):
                    raise ResolutionError(
                        f"'{cid}' board identity constraint is incomplete")
                if "board_id_mask" in entry:
                    for field in ("board_id_mask", "board_id_required_bits"):
                        integer(entry[field], (1 << 64) - 1, f"'{cid}' {field}")
                    if (entry["board_id_required_bits"]
                            & ~entry["board_id_mask"]):
                        raise ResolutionError(
                            f"'{cid}' required board bits exceed mask")
                    if ("board_id_word" in entry
                            and entry["board_id_word"] & entry["board_id_mask"]
                            != entry["board_id_required_bits"]):
                        raise ResolutionError(
                            f"'{cid}' board identity violates configured mask")
                identity = component.get("identity", {})
                if product in TEZRO_RUNTIME_PRODUCTS:
                    if "hardware_revision" in identity:
                        integer(identity["hardware_revision"], 15,
                                f"'{cid}' hardware_revision")
                else:
                    required(identity, "hardware_revision", f"Bedrock '{cid}'")
                    integer(identity["hardware_revision"], 15,
                            f"'{cid}' hardware_revision")
                integer(entry.get("local_region"), 63, f"'{cid}' local_region")
                integer(entry.get("initiator_region"), 63,
                        f"'{cid}' initiator_region")
                mask = entry.get("installed_bank_mask", {})
                if not isinstance(mask, dict):
                    raise ResolutionError(
                        f"'{cid}' installed bank mask must be a policy")
                if (mask.get("mode") == "fixed"
                        and set(mask) == {"mode", "value"}):
                    integer(mask["value"], 255, f"'{cid}' installed_bank_mask")
                elif mask != {"mode": "fitted-banks"}:
                    raise ResolutionError(
                        f"'{cid}' installed bank mask policy is invalid")
            elif section == "l1_controllers":
                if "profile" in entry:
                    # An Origin 3000 brick profile owns its type letter.
                    if entry["profile"] not in {"cbrick", "ibrick", "nbrick",
                                                "vbrick", "g2brick", "pbrick",
                                                "pxbrick", "ixbrick"}:
                        raise ResolutionError(
                            f"'{cid}' names unsupported L1 profile "
                            f"'{entry['profile']}'")
                    if set(entry) & {"reported_type", "mac_eeprom_input"}:
                        raise ResolutionError(
                            f"'{cid}' L1 profile '{entry['profile']}' takes "
                            "no reported type or MAC input")
                    if "partition" in entry and entry["profile"] != "cbrick":
                        raise ResolutionError(
                            f"'{cid}' L1 profile '{entry['profile']}' holds "
                            "no partition; only a C-brick's controller does")
                else:
                    required(entry, "reported_type", f"'{cid}'")
                    integer(entry["reported_type"], 255,
                            f"'{cid}' reported_type", 1)
                    if "partition" in entry:
                        raise ResolutionError(
                            f"'{cid}' has an L1 partition without an "
                            "Origin 3000 profile")
                if "partition" in entry:
                    integer(entry["partition"], 63, f"'{cid}' partition", 1)
                if "node_board" in entry:
                    board = entry["node_board"]
                    if (not isinstance(board, dict)
                            or set(board) != {"processors", "name", "part",
                                              "revision"}):
                        raise ResolutionError(
                            f"'{cid}' node_board needs processors, name, "
                            "part and revision")
                if "revision" in entry:
                    revision = entry["revision"]
                    if (not isinstance(revision, dict)
                            or set(revision) != {"major", "minor", "patch"}):
                        raise ResolutionError(
                            f"'{cid}' requires a complete L1 revision")
                    for field, value in revision.items():
                        integer(value, 2147483647,
                                f"'{cid}' L1 revision {field}")
            elif section == "io_boards":
                required(entry, "ioc3_subsystem_id", f"'{cid}'")
                integer(entry["ioc3_subsystem_id"], 65535,
                        f"'{cid}' ioc3_subsystem_id")
                if entry.get("mac_source") not in {"none", "module-l1"}:
                    raise ResolutionError(
                        f"'{cid}' has no supported MAC source")
            else:
                integer(entry.get("revision"), 255, f"'{cid}' PCI revision")


def validate_board_identity_overrides(model: dict[str, Any]) -> None:
    """`machine.emulation.board_identity_overrides`, if present, corrects the
    compiled one-wire `identity.part` of a board component a product selects
    from a reusable module layer it cannot edit in place. Sparse by design,
    the same way `hub_ni_revision_overrides` is: a product names only the
    boards whose part it needs to state explicitly, and every other board
    keeps its own authored value.
    """
    emulation = model.get("machine", {}).get("emulation", {})
    overrides = emulation.get("board_identity_overrides")
    if overrides is None:
        return
    if not isinstance(overrides, list):
        raise ResolutionError("board_identity_overrides must be a list")
    components = {item["id"]: item for item in model.get("components", [])}
    seen: set[str] = set()
    for entry in overrides:
        if (not isinstance(entry, dict) or
                set(entry) != {"component", "part", "reason"} or
                not isinstance(entry["component"], str) or
                not isinstance(entry["part"], str) or not entry["part"].strip() or
                not isinstance(entry["reason"], str) or not entry["reason"].strip()):
            raise ResolutionError("invalid board identity override entry")
        cid = entry["component"]
        if cid not in components:
            raise ResolutionError(f"board identity override names unknown component '{cid}'")
        if components[cid].get("kind") != "board":
            raise ResolutionError(f"component '{cid}' is not a board")
        if cid in seen:
            raise ResolutionError(f"board identity override has repeated component '{cid}'")
        seen.add(cid)


def reject_reference_implementation(model: dict[str, Any]) -> None:
    machine = model.get("machine")
    if not isinstance(machine, dict) or machine.get("model_role") != "reference":
        return

    def visit(value: Any, path: str) -> None:
        if isinstance(value, dict):
            for key, child in value.items():
                child_path = f"{path}.{key}" if path else key
                if key in IMPLEMENTATION_FIELDS:
                    raise ResolutionError(
                        "reference model cannot contain implementation state at "
                        f"{child_path}"
                    )
                visit(child, child_path)
        elif isinstance(value, list):
            for index, child in enumerate(value):
                visit(child, f"{path}[{index}]")

    visit(model, "")


def reject_routed_firmware_graphs(model):
    composition = model.get("composition", {})
    if (model.get("machine", {}).get("model_role") != "emulation-target" or
            _fabric_topology(model) != "router"):
        return False
    if any("module_role" in item for item in composition.get("module_instances", [])):
        raise ResolutionError("routed target must not assign firmware graph module roles")
    return True


def component_exclusions(
        declarations: list[tuple[str, Any]], components: Any) -> list[dict[str, Any]]:
    exclusions: list[dict[str, Any]] = []
    components = components if isinstance(components, list) else []
    seen: dict[tuple[str | None, str | None], str] = {}
    for owner, value in declarations:
        if value is None:
            continue
        if not isinstance(value, list) or not value:
            raise ResolutionError(f"{owner} excluded_components must be a non-empty list")
        for index, exclusion in enumerate(value):
            where = f"{owner} excluded_components entry {index}"
            if not isinstance(exclusion, dict):
                raise ResolutionError(f"{where} must be a mapping")
            unknown = sorted(set(exclusion) - EXCLUSION_FIELDS)
            if unknown:
                raise ResolutionError(f"{where} has unsupported field '{unknown[0]}'")
            match = exclusion.get("match")
            if (not isinstance(match, dict) or not match or
                    set(match) - EXCLUSION_MATCH_FIELDS):
                raise ResolutionError(f"{where} match must select by id, kind, or both")
            if any(not isinstance(item, str) or not item for item in match.values()):
                raise ResolutionError(f"{where} selector values must be non-empty strings")
            reason = exclusion.get("reason")
            if not isinstance(reason, str) or not reason:
                raise ResolutionError(f"{where} requires a reason")
            selector = (match.get("id"), match.get("kind"))
            label = _selector_label(match)
            if selector in seen:
                raise ResolutionError(
                    f"duplicate excluded_components selector {label} in "
                    f"{seen[selector]} and {owner}"
                )
            seen[selector] = owner
            for component in components:
                if (isinstance(component, dict) and
                        all(component.get(field) == value
                            for field, value in match.items())):
                    raise ResolutionError(
                        f"{owner} excludes component '{component.get('id')}' matching "
                        f"{label}, but the resolved inventory contains it"
                    )
            exclusions.append(copy_data(exclusion))
    return exclusions


def check_composition(model: dict[str, Any]) -> dict[str, Any]:
    """Run every post-resolution composition invariant, in order.

    The order matches what a resolved model must satisfy end to end: routed
    firmware graphs, reference-model purity, the emulation profile, CPU and
    memory populations, direct references, physical slots, connector
    population, connector ports, XIO cables, router node ports, brick
    types, synthetic identities, initial module numbers, hub NI revision
    overrides, board identity overrides, and the excluded_components ledger
    the resolved model itself carries. Each check raises on its own first
    violation; nothing here collects a list, matching the resolver's
    fail-fast style.
    """
    if not isinstance(model.get("composition"), dict):
        raise ResolutionError("system model requires composition")
    reject_routed_firmware_graphs(model)
    reject_reference_implementation(model)
    validate_emulation_profile(model)
    validate_model_cpu_populations(model)
    validate_model_memory_population(model)
    validate_direct_model_references(model)
    validate_physical_slots(model)
    validate_connector_population(model)
    validate_connector_ports(model)
    validate_xio_cables(model)
    validate_router_ports(model)
    validate_brick_types(model)
    validate_synthetic_identities(model)
    validate_unique_synthetic_serials(model)
    validate_initial_module_numbers(model)
    validate_rack_numbers(model)
    validate_hub_ni_revision_overrides(model)
    validate_board_identity_overrides(model)
    validate_system_timekeepers(model)
    validate_initialization_policy(model)
    component_exclusions([("model", model.get("excluded_components"))], model.get("components"))
    return model
