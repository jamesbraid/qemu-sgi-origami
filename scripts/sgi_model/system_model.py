# SPDX-License-Identifier: BSD-3-Clause

"""Resolve layered system models into complete consumer dictionaries."""

from __future__ import annotations

import copy
import pathlib
import re
from typing import Any

import yaml


from .exceptions import ResolutionError
from . import model_composition
from . import model_graphics


def _cpu_variant_pair(value: Any, label: str) -> dict[str, Any]:
    if (not isinstance(value, dict) or
            set(value) - CPU_VARIANT_FIELDS - {"part", "id_suffix"} or
            not isinstance(value.get("clock_mhz"), int) or
            not isinstance(value.get("cache_mib"), int)):
        raise ResolutionError(
            f"{label} must name clock_mhz and cache_mib, and may add part "
            "and id_suffix")
    if value.get("id_suffix", "processor") not in ("processor", "none"):
        raise ResolutionError(f"{label} id_suffix must be processor or none")
    return {key: value[key] for key in ("part", "clock_mhz", "cache_mib",
                                        "id_suffix") if key in value}


CPU_IDENTITY_FIELDS = ("processor_identification", "fpu_identification", "cache_clock_mhz")


def _attach_cpu_selection(
        components: list[Any], catalogue: list[Any],
        selection: dict[str, Any] | None) -> None:
    """Attach each named slot's catalogued CPU variant to its component.

    The architecture's processors catalogue carries the part's clock and
    cache SKUs once; a product names the installed default and, for a slot
    whose id appears in this particular components list, the resolver
    copies the matching variant onto it as `identity`. Called once on the
    resolved model's own components and once per module instance on its
    still-unprefixed copy, so a slot id is authored the way its owning
    module or product names it, never with an instance prefix.

    The catalogue may also carry a variant's identity registers and cache
    clock (`CPU_IDENTITY_FIELDS`), established for some clock/cache SKUs and
    not others -- unlike clock_mhz/cache_mib, a component may still author
    these directly (the Origin 200 family does, predating this catalogue
    entry); when both are present they must agree, and when the catalogue
    carries the field and the component does not, this fills it in.
    """
    if selection is None:
        return
    if not isinstance(selection, dict) or set(selection) - CPU_SELECTION_FIELDS:
        raise ResolutionError(
            "cpu_selection must contain only default, slots and offered")
    default = _cpu_variant_pair(selection.get("default"), "cpu_selection default")
    slots = selection.get("slots", [])
    if (not isinstance(slots, list) or
            not all(isinstance(item, str) and item for item in slots)):
        raise ResolutionError("cpu_selection slots must be a list of component ids")
    catalogue_by_part = {
        entry["part"]: entry for entry in catalogue if isinstance(entry, dict)
    }
    by_id = {
        component["id"]: component for component in components
        if isinstance(component, dict) and isinstance(component.get("id"), str)
    }
    for slot in slots:
        component = by_id.get(slot)
        if component is None:
            continue
        if component.get("kind") != "cpu":
            raise ResolutionError(f"cpu_selection slot '{slot}' is not a CPU component")
        identity = component.get("identity") or {}
        catalogued = CPU_VARIANT_FIELDS | {"variants"}
        if catalogued & set(identity):
            raise ResolutionError(
                f"CPU component '{slot}' authors {sorted(catalogued & set(identity))[0]} "
                "directly; cpu_selection must supply it"
            )
        part = default.get("part", component.get("hardware_kind"))
        if part != component.get("hardware_kind"):
            # A preset fits another part in the module's CPU slot.
            component["hardware_kind"] = part
            component["name"] = f"{part.upper()} processor"
        entry = catalogue_by_part.get(part)
        if entry is None:
            raise ResolutionError(
                f"CPU component '{slot}' names uncatalogued part '{part}'"
            )
        variants = entry.get("variants")
        if not isinstance(variants, list) or not variants:
            raise ResolutionError(f"catalogued part '{part}' has no variants")
        variant = next(
            (item for item in variants
             if item.get("clock_mhz") == default["clock_mhz"]
             and item.get("cache_mib") == default["cache_mib"]),
            None,
        )
        if variant is None:
            raise ResolutionError(
                f"CPU component '{slot}' selection {default} is not a "
                f"catalogued '{part}' variant"
            )
        merged = {
            **identity,
            "clock_mhz": variant["clock_mhz"],
            "cache_mib": variant["cache_mib"],
            "variants": [
                {"clock_mhz": item["clock_mhz"], "cache_mib": item["cache_mib"]}
                for item in variants
            ],
        }
        for field in CPU_IDENTITY_FIELDS:
            if field not in variant:
                continue
            if field in identity and identity[field] != variant[field]:
                raise ResolutionError(
                    f"CPU component '{slot}' authors {field} directly with a "
                    "value disagreeing with the catalogued part"
                )
            merged[field] = variant[field]
        component["identity"] = merged


def _attach_processor_reset_mode(
        resolved: dict[str, Any], catalogue: list[Any],
        selection: dict[str, Any] | None) -> None:
    """Fill in the catalogued reset-mode word for the product's default CPU.

    The processors catalogue carries the R10000 reset-mode fields once per
    clock and cache SKU; a product selecting that SKU gets the same mode
    word without re-authoring it. Only touches a product that already
    authors machine.firmware_config (an emulation target's own board and
    flash facts establish that); a reference projection or one naming an
    uncatalogued reset mode is left alone. A product that authors
    processor_reset_mode directly must still agree with the catalogue.
    """
    if not isinstance(selection, dict):
        return
    firmware_config = resolved.get("machine", {}).get("firmware_config")
    if not isinstance(firmware_config, dict):
        return
    default = selection.get("default")
    if not isinstance(default, dict):
        return
    reset_mode = None
    for entry in catalogue:
        if not isinstance(entry, dict):
            continue
        for variant in entry.get("variants", []):
            if (isinstance(variant, dict) and
                    variant.get("clock_mhz") == default.get("clock_mhz") and
                    variant.get("cache_mib") == default.get("cache_mib")):
                reset_mode = variant.get("reset_mode")
    if reset_mode is None:
        return
    existing = firmware_config.get("processor_reset_mode")
    if existing is None:
        firmware_config["processor_reset_mode"] = copy.deepcopy(reset_mode)
    elif existing != reset_mode:
        raise ResolutionError(
            "firmware_config processor_reset_mode disagrees with the "
            "catalogued reset mode for the selected CPU variant"
        )


def _attach_processor_options(
        resolved: dict[str, Any], catalogue: list[Any],
        selection: dict[str, Any] | None) -> None:
    """Record the processor modules a launch may select for this product.

    `cpu_selection.offered` lists them, the product's default first. Each
    must name a catalogued part and clock/cache variant, so the compiler
    finds its identity registers and reset mode in the catalogue rather
    than in a second copy here.
    """
    if not isinstance(selection, dict) or "offered" not in selection:
        return
    offered = selection["offered"]
    if not isinstance(offered, list) or not offered:
        raise ResolutionError("cpu_selection offered must be a non-empty list")
    variants = {
        (entry.get("part"), item.get("clock_mhz"), item.get("cache_mib"))
        for entry in catalogue if isinstance(entry, dict)
        for item in entry.get("variants", []) if isinstance(item, dict)
    }
    by_id = {
        component.get("id"): component
        for component in resolved.get("components", [])
        if isinstance(component, dict)
    }
    parts = {by_id[slot].get("hardware_kind")
             for slot in selection.get("slots", []) if slot in by_id}
    options = []
    for item in offered:
        if (not isinstance(item, dict) or
                not PROCESSOR_OPTION_REQUIRED <= set(item) or
                set(item) - PROCESSOR_OPTION_REQUIRED
                - PROCESSOR_OPTION_IDENTITY or
                not isinstance(item["part"], str) or
                not isinstance(item["clock_mhz"], int) or
                not isinstance(item["cache_mib"], int) or
                not isinstance(item["processors_per_node"], list) or
                not item["processors_per_node"] or
                not all(isinstance(count, int) and count > 0
                        for count in item["processors_per_node"])):
            raise ResolutionError(
                "cpu_selection offered entries must name part, clock_mhz, "
                "cache_mib and processors_per_node, and may add only "
                + ", ".join(sorted(PROCESSOR_OPTION_IDENTITY)))
        key = (item["part"], item["clock_mhz"], item["cache_mib"])
        if key not in variants:
            raise ResolutionError(
                f"cpu_selection offers {item['part']} {item['clock_mhz']} MHz/"
                f"{item['cache_mib']} MiB, which is not a catalogued variant")
        if any((option["part"], option["clock_mhz"], option["cache_mib"]) ==
               key for option in options):
            raise ResolutionError(
                f"cpu_selection offers {item['part']} {item['clock_mhz']} MHz/"
                f"{item['cache_mib']} MiB twice")
        options.append(copy.deepcopy(item))
    default = selection.get("default") or {}
    key = (default.get("clock_mhz"), default.get("cache_mib"))
    # A product that extends another changes only the default, so the
    # inherited list is put in the default's order here.
    options.sort(key=lambda option: (option["clock_mhz"],
                                     option["cache_mib"]) != key)
    first = options[0]
    if ((first["clock_mhz"], first["cache_mib"]) != key or
            (parts and parts != {first["part"]})):
        raise ResolutionError(
            "cpu_selection offered must include the default processor")
    if default.get("id_suffix") == "none":
        # The default's offering id keeps no processor suffix, as an id
        # issued before the topology had a second module does.
        first["bare_id"] = True
    resolved.setdefault("machine", {})["processor_options"] = options


REQUIRED_KINDS = {"architecture", "assembly", "product"}
KNOWN_KINDS = REQUIRED_KINDS | {"module"}
MODULE_GRAPH_FIELDS = (
    "components", "buses", "connections", "interrupts", "open_questions"
)
OPTIONAL_MODULE_GRAPH_FIELDS = ("links", "xio_cables")
MODULE_INSTANCE_FIELDS = {
    "model", "prefix", "parent", "omit_buses",
    "observed_hardware", "module_role", "physical_slot", "bus_bindings",
    "adopt_roots",
}
NESTED_MODULE_INSTANCE_FIELDS = {"model", "id", "parent", "physical_slot"}
OBSERVED_HARDWARE_FIELDS = {"mode", "sources", "note"}
CPU_SELECTION_FIELDS = {"default", "slots", "offered"}
PROCESSOR_OPTION_REQUIRED = {"part", "clock_mhz", "cache_mib",
                             "processors_per_node"}
# What an offered module adds when its board, not its clock and cache
# alone, fixes it: the processor revision and the node board it is soldered
# to (the IP53 boards), and the Bedrock board identity and flash word a
# C-brick's PIMM brings (the IP35 boards).
PROCESSOR_OPTION_IDENTITY = {"processor_identification", "node_board",
                             "board_id_word", "cpu_mode_word"}
CPU_VARIANT_FIELDS = {"clock_mhz", "cache_mib"}


def _resolve_source_key(key: str, table: dict[str, Any], what: str) -> str:
    """Look up one short source-table key and return its citation string.

    A citation checker (tools/check-citations) now resolves a fact's own
    sources: entries directly against the document catalogue, so a table
    entry carries the finished citation and nothing folds several entries'
    shared boilerplate together the way the retired {prefix, suffix} form
    once did; a file still keeping a per-file table is one the citation
    checker reports as not yet converted to direct citations.
    """
    entry = table[key]
    if not isinstance(entry, str) or not entry:
        raise ResolutionError(f"{what} sources table entry '{key}' must be a non-empty string")
    return entry


def _expand_source_table(value: Any, table: dict[str, Any], what: str) -> Any:
    """Replace every "sources:" list's table-key strings with their full
    citation, leaving anything not found in the table untouched -- a plain
    citation string authored directly, without a table entry, still works."""
    if isinstance(value, dict):
        result = {}
        for key, child in value.items():
            if key == "sources" and isinstance(child, list):
                result[key] = [
                    _resolve_source_key(item, table, what) if
                    isinstance(item, str) and item in table else item
                    for item in child
                ]
            else:
                result[key] = _expand_source_table(child, table, what)
        return result
    if isinstance(value, list):
        return [_expand_source_table(item, table, what) for item in value]
    return value


def _read_yaml(path: pathlib.Path, what: str) -> dict[str, Any]:
    try:
        document = yaml.safe_load(path.read_text())
    except FileNotFoundError as exc:
        raise ResolutionError(f"missing {what} '{path}'") from exc
    except yaml.YAMLError as exc:
        raise ResolutionError(f"{what} '{path}' is not parseable YAML: {exc}") from exc

    if not isinstance(document, dict):
        raise ResolutionError(f"{what} '{path}' must be a mapping")
    table = document.pop("sources", None)
    if table is not None:
        label = f"{what} '{path}'"
        if not isinstance(table, dict):
            raise ResolutionError(f"{label} sources table must be a mapping")
        document = _expand_source_table(document, table, label)
    return document


def _overlay(base: dict[str, Any], over: dict[str, Any]) -> dict[str, Any]:
    """@over on top of @base: mappings merge, anything else replaces."""
    for key, value in over.items():
        if isinstance(base.get(key), dict) and isinstance(value, dict):
            _overlay(base[key], value)
        else:
            base[key] = value
    return base


def _extend_value(base: Any, extension: Any) -> Any:
    """Merge an extending layer's value onto its base: mappings merge by
    key, lists append, anything else is replaced."""
    if isinstance(base, dict) and isinstance(extension, dict):
        merged = copy.deepcopy(base)
        for key, value in extension.items():
            merged[key] = (_extend_value(base[key], value)
                           if key in base else copy.deepcopy(value))
        return merged
    if isinstance(base, list) and isinstance(extension, list):
        return copy.deepcopy(base) + copy.deepcopy(extension)
    return copy.deepcopy(extension)


def _apply_extends(
        path: pathlib.Path, document: dict[str, Any],
        chain: tuple[pathlib.Path, ...] = ()) -> dict[str, Any]:
    """Resolve `layer.extends`: a layer that names a base layer file in
    its own directory is that layer plus what it adds, so a variant of a
    module or product states only its difference. `omit` drops dotted key
    paths from the base first, for a field the variant must not carry."""
    layer = document.get("layer")
    reference = layer.get("extends") if isinstance(layer, dict) else None
    # "extends: <id>" is a preset, which _layer overlays; this takes a file name.
    if reference and isinstance(reference, str) and not reference.endswith(".yaml"):
        return document
    if reference is None:
        if isinstance(layer, dict) and "omit" in layer:
            raise ResolutionError(f"layer '{path}' has omit without extends")
        return document
    if (not isinstance(reference, str) or not reference or
            pathlib.PurePath(reference).name != reference):
        raise ResolutionError(
            f"layer '{path}' extends must name a file in its own directory")
    base_path = path.parent / reference
    if base_path in chain or base_path == path:
        raise ResolutionError(f"layer '{path}' extends itself")
    base = _apply_extends(
        base_path, _read_yaml(base_path, "layer"), (*chain, path))
    base_layer = base.get("layer")
    if (not isinstance(base_layer, dict) or
            base_layer.get("kind") != layer.get("kind")):
        raise ResolutionError(
            f"layer '{path}' extends a layer of another kind")
    omit = layer.get("omit", [])
    if (not isinstance(omit, list) or
            not all(isinstance(item, str) and item for item in omit)):
        raise ResolutionError(
            f"layer '{path}' omit must list dotted key paths")
    base_layer = copy.deepcopy(base_layer)
    for dotted in omit:
        *parents, leaf = dotted.split(".")
        node = base_layer
        for key in parents:
            node = node.get(key) if isinstance(node, dict) else None
        if not isinstance(node, dict) or leaf not in node:
            raise ResolutionError(
                f"layer '{path}' omits '{dotted}', which its base lacks")
        del node[leaf]
    extension = {key: value for key, value in layer.items()
                 if key not in ("extends", "omit")}
    return {**document, "layer": _extend_value(base_layer, extension)}


def _layer(path: pathlib.Path, document: dict[str, Any] | None = None) -> dict[str, Any]:
    if document is None:
        document = _read_yaml(path, "layer")
    document = _apply_extends(path, document)
    if document.get("layer_version") != 1:
        raise ResolutionError(f"layer '{path}' has no supported layer_version")
    layer = document.get("layer")
    if not isinstance(layer, dict):
        raise ResolutionError(f"layer '{path}' has no layer mapping")
    if "extends" in layer:
        # A preset: the base layer of the same kind with its own fields on top.
        base_id = layer.pop("extends")
        base = _layer(path.with_name(f"{base_id}.yaml"))
        if base.get("kind") != layer.get("kind"):
            raise ResolutionError(
                f"layer '{path}' extends '{base_id}', which is not a "
                f"{layer.get('kind')}")
        layer = _overlay(base, layer)
    kind = layer.get("kind")
    ident = layer.get("id")
    if kind not in KNOWN_KINDS:
        raise ResolutionError(f"layer '{path}' has unknown kind '{kind}'")
    if not isinstance(ident, str) or not ident:
        raise ResolutionError(f"{kind} layer '{path}' has no id")
    if kind == "assembly" and (
            not isinstance(layer.get("platform"), str) or not layer["platform"]):
        raise ResolutionError(f"assembly '{ident}' has no software platform identity")
    if kind == "module":
        data = layer.get("data")
        if (not isinstance(data, dict) or
                set(data) - set(MODULE_GRAPH_FIELDS) -
                set(OPTIONAL_MODULE_GRAPH_FIELDS) - {"module_instances"}):
            raise ResolutionError(f"module '{ident}' must contain only physical graph collections")
        if "module_instances" in data:
            layer["data"] = data = _expand_nested_module_instances(path, data)
        model_composition.validate_component_ids(data)
    return layer


def _require_layers(selected: dict[str, dict[str, Any]]) -> None:
    for layer in selected.values():
        kind = layer["kind"]
        ident = layer["id"]
        requirements = layer.get("requires", {})
        if not isinstance(requirements, dict):
            raise ResolutionError(f"{kind} '{ident}' requirements must be a mapping")
        for required_kind, required_id in requirements.items():
            actual = selected.get(required_kind, {}).get("id")
            if actual != required_id:
                required = f"{required_kind} '{required_id}'"
                detail = (f"missing {required}" if actual is None else
                          f"{required}, got '{actual}'")
                raise ResolutionError(f"{kind} '{ident}' requires {detail}")


def _record_owners(
        owners: dict[str, str], value: Any, path: tuple[str, ...],
        owner: str) -> None:
    owners[".".join(path)] = owner
    if isinstance(value, dict):
        for key, child in value.items():
            _record_owners(owners, child, (*path, key), owner)


def _merge_mapping(
        target: dict[str, Any], incoming: dict[str, Any],
        owners: dict[str, str], owner: str,
        path: tuple[str, ...] = ()) -> None:
    for key, value in incoming.items():
        key_path = (*path, key)
        field = ".".join(key_path)
        if key not in target:
            target[key] = copy.deepcopy(value)
            _record_owners(owners, value, key_path, owner)
            continue
        current = target[key]
        if isinstance(current, dict) and isinstance(value, dict):
            _merge_mapping(current, value, owners, owner, key_path)
            continue
        if current != value:
            raise ResolutionError(
                f"conflicting resolved field '{field}' is supplied by both "
                f"{owners[field]} and {owner}"
            )


def _merge_data(selected: dict[str, dict[str, Any]]) -> dict[str, Any]:
    resolved: dict[str, Any] = {}
    owners: dict[str, str] = {}
    for kind in ("architecture", "assembly"):
        layer = selected[kind]
        contract = layer.get("contract")
        if contract is None:
            continue
        if not isinstance(contract, dict):
            raise ResolutionError(f"{kind} '{layer['id']}' contract must be a mapping")
        _merge_mapping(resolved, {"machine": contract}, owners,
                       f"{kind} '{layer['id']}' contract")
    for layer in selected.values():
        data = layer.get("data", {})
        if not isinstance(data, dict):
            raise ResolutionError(
                f"{layer['kind']} '{layer['id']}' data must be a mapping"
            )
        _merge_mapping(
            resolved, data, owners,
            layer.get("owner", f"{layer['kind']} '{layer['id']}'"),
        )
    return resolved


def contains_observed_hardware(value: Any) -> bool:
    """Whether any nested fact claims a hardware observation."""
    if isinstance(value, dict):
        return (value.get("provenance") == "observed-hardware" or
                any(contains_observed_hardware(child)
                    for child in value.values()))
    if isinstance(value, list):
        return any(contains_observed_hardware(child) for child in value)
    return False


def _validate_observed_hardware_basis(value: Any) -> dict[str, Any] | None:
    if value is None:
        return None
    if not isinstance(value, dict):
        raise ResolutionError("observed_hardware instance basis must be a mapping")
    unknown = sorted(set(value) - OBSERVED_HARDWARE_FIELDS)
    if unknown:
        raise ResolutionError(
            f"observed_hardware instance basis has unsupported field '{unknown[0]}'"
        )
    if value.get("mode") not in {"direct", "projected"}:
        raise ResolutionError(
            "observed_hardware instance basis mode must be direct or projected"
        )
    sources = value.get("sources")
    if (not isinstance(sources, list) or not sources or
            not all(isinstance(source, str) and source for source in sources)):
        raise ResolutionError(
            "observed_hardware instance basis requires non-empty sources"
        )
    note = value.get("note")
    if not isinstance(note, str) or not note:
        raise ResolutionError(
            "observed_hardware instance basis requires a non-empty note"
        )
    return copy.deepcopy(value)


def _apply_observed_hardware_basis(value: Any, basis: dict[str, Any]) -> Any:
    if isinstance(value, dict):
        rewritten = {
            key: _apply_observed_hardware_basis(child, basis)
            for key, child in value.items()
        }
        if value.get("provenance") == "observed-hardware":
            if basis["mode"] == "projected":
                rewritten["provenance"] = "derived"
            rewritten["sources"] = list(dict.fromkeys(
                copy.deepcopy(value.get("sources", [])) +
                copy.deepcopy(basis["sources"])
            ))
        return rewritten
    if isinstance(value, list):
        return [_apply_observed_hardware_basis(child, basis) for child in value]
    return copy.deepcopy(value)


def _refuse_outside_references(
        graph: dict[str, list[Any]], component_ids: set[Any]) -> None:
    """Refuse a module that names a component it does not contain.

    An unprefixed name that escapes the instance resolves only while the
    enclosing graph has exactly one component of that name; with two
    C-bricks, "bedrock" is ambiguous. A module reaches outside itself only
    through an undeclared bus that its instance binds with bus_bindings.
    """
    def check(ident: Any) -> None:
        if isinstance(ident, str) and ident not in component_ids:
            raise ResolutionError(
                f"module names component '{ident}' outside its instance; "
                "connect it through a bus the instance binds with bus_bindings")

    for connection in graph["connections"]:
        check(connection.get("component"))
        check(connection.get("controlled_by"))
    for bus in graph["buses"]:
        check(bus.get("master"))
        for master in bus.get("masters", []):
            check(master)
    for interrupt in graph["interrupts"]:
        check(interrupt.get("source"))
        for hop in interrupt.get("chain", []):
            check(hop.get("at"))
    for component in graph["components"]:
        for region in component.get("regions", []):
            check(region.get("relative_to"))
    for cable in graph.get("xio_cables", []):
        for end in cable.get("ends", []):
            check(end)


def _instantiate_module_graph(
        contract: dict[str, Any], *, prefix: str, parent: str,
        omit_buses: list[str],
        module_index: int = 0,
        observed_hardware: dict[str, Any] | None = None,
        root_id: str | None = None,
        bus_bindings: dict[str, str] | None = None,
        adopt_roots: bool = False) -> dict[str, list[Any]]:
    """Copy one resolved machine's graph as a prefixed physical module.

    This deliberately imports only the graph collections. Machine identity,
    address spaces, firmware configuration and product population remain owned
    by the composition that instantiates the module.

    `bus_bindings` maps a bus the module names but does not declare -- the
    upstream bus a fitted board plugs into -- to a bus of the enclosing
    graph, so one board layer fits any slot. Every undeclared bus a
    connection names must be bound, and every binding must be used.

    `root_id`, when given, replaces the prefixed containment root's id
    everywhere a reference would otherwise get `prefix` prepended -- a
    nested module_instances declaration names its own instance directly
    (an Origin 2000 node board becomes "node-board-1", not
    "node-board-1-node-board") while its interior still gets the ordinary
    prefix.

    `adopt_roots` accepts a module authored flat, with several containment
    roots, and makes every one of them a child of `parent`. The Origin 300
    base module is such a layer: its one-chassis composition merges it
    directly, where the product itself is the chassis, so it names no
    chassis component of its own. A composition that instances it twice
    supplies the enclosing module component instead. Without the flag a
    second root is still refused, since it usually means a component whose
    parent was left out by mistake.
    """
    graph: dict[str, list[Any]] = {}
    for field in MODULE_GRAPH_FIELDS:
        values = contract.get(field, [])
        if not isinstance(values, list):
            raise ResolutionError(
                f"module contract field '{field}' must be a list"
            )
        graph[field] = copy.deepcopy(values)
    for field in OPTIONAL_MODULE_GRAPH_FIELDS:
        if field in contract:
            values = contract[field]
            if not isinstance(values, list):
                raise ResolutionError(
                    f"module contract field '{field}' must be a list")
            graph[field] = copy.deepcopy(values)
    for cable in graph.get("xio_cables", []):
        if (not isinstance(cable, dict) or
                not isinstance(cable.get("ends"), list)):
            raise ResolutionError(
                "module XIO cable must be a mapping with ends")

    basis = _validate_observed_hardware_basis(observed_hardware)
    if contains_observed_hardware(graph):
        if basis is None:
            raise ResolutionError(
                "module instance copies observed-hardware claims without an instance basis"
            )
        graph = _apply_observed_hardware_basis(graph, basis)

    components = graph["components"]
    original_component_ids = {
        item.get("id") for item in components if isinstance(item, dict)
    }
    _refuse_outside_references(graph, original_component_ids)
    omitted_components = {
        component["id"] for component in components
        if (isinstance(component, dict) and
            isinstance(component.get("id"), str) and
            isinstance(component.get("optional"), dict) and
            component["optional"].get("node") != module_index)
    }
    while True:
        omitted_children = {
            component["id"] for component in components
            if (isinstance(component, dict) and
                isinstance(component.get("id"), str) and
                component.get("parent") in omitted_components)
        }
        if omitted_children <= omitted_components:
            break
        omitted_components |= omitted_children
    components = [
        component for component in components
        if component.get("id") not in omitted_components
    ]
    graph["components"] = components
    if "links" in graph:
        retained_links = []
        for link in graph["links"]:
            if not isinstance(link, dict):
                raise ResolutionError("module link must be a mapping")
            source, target = link.get("source"), link.get("target")
            if (not isinstance(source, str) or not source or
                    not isinstance(target, str) or not target):
                raise ResolutionError("module link requires source and target ids")
            if source not in original_component_ids or target not in original_component_ids:
                raise ResolutionError(
                    f"module link '{source}' to '{target}' has a dangling endpoint"
                )
            if source in omitted_components or target in omitted_components:
                continue
            retained_links.append(link)
        graph["links"] = retained_links
    if "xio_cables" in graph:
        graph["xio_cables"] = [
            cable for cable in graph["xio_cables"]
            if not set(cable["ends"]) & omitted_components
        ]
    buses = graph["buses"]
    component_ids = {
        item.get("id") for item in components if isinstance(item, dict)
    }
    bus_ids = {item.get("id") for item in buses if isinstance(item, dict)}
    containment_roots = sorted(
        item["id"] for item in components
        if (isinstance(item, dict) and isinstance(item.get("id"), str) and
            item.get("parent") not in component_ids)
    )
    if not containment_roots:
        raise ResolutionError("module contract has no containment root")
    if len(containment_roots) > 1 and not (adopt_roots and root_id is None):
        raise ResolutionError(
            "module contract has multiple containment roots: " +
            ", ".join(containment_roots)
        )
    root = containment_roots[0]
    roots = set(containment_roots)

    def _renamed(ident: str) -> str:
        return root_id if (root_id is not None and ident == root) else prefix + ident

    unknown_omissions = sorted(set(omit_buses) - bus_ids)
    if unknown_omissions:
        raise ResolutionError(
            f"module instance omits unknown bus '{unknown_omissions[0]}'"
        )

    for bus in buses:
        if bus.get("id") not in omit_buses and "masters" in bus:
            for master in bus["masters"]:
                if master in omitted_components:
                    raise ResolutionError(
                        f"retained I2C bus '{bus['id']}' omits master '{master}'")

    graph["buses"] = [
        bus for bus in buses
        if (bus.get("id") not in omit_buses and
            bus.get("master") not in omitted_components)
    ]
    bindings = {} if bus_bindings is None else bus_bindings
    if (not isinstance(bindings, dict) or
            not all(isinstance(key, str) and key and isinstance(value, str) and value
                    for key, value in bindings.items())):
        raise ResolutionError("module instance bus_bindings must map bus ids to bus ids")
    undeclared = {
        connection.get("bus") for connection in graph["connections"]
        if connection.get("bus") not in bus_ids
    }
    for bus_id in sorted(undeclared - bindings.keys()):
        raise ResolutionError(
            f"module connects to undeclared bus '{bus_id}' with no bus_bindings entry")
    for bus_id in sorted(bindings.keys() - undeclared):
        raise ResolutionError(
            f"module instance binds bus '{bus_id}', which is not an undeclared bus "
            "a connection names")
    retained_bus_ids = {bus.get("id") for bus in graph["buses"]}
    # A connection to a bound bus attaches the module to its enclosing graph
    # (a fitted board's Bridge on its connector's crosstalk bus); one to a
    # bus the instance omits or drops goes with the bus.
    graph["connections"] = [
        connection for connection in graph["connections"]
        if ((connection.get("bus") in retained_bus_ids or
             connection.get("bus") not in bus_ids) and
            connection.get("component") not in omitted_components and
            connection.get("controlled_by") not in omitted_components)
    ]
    graph["interrupts"] = [
        interrupt for interrupt in graph["interrupts"]
        if (interrupt.get("source") not in omitted_components and
            all(hop.get("at") not in omitted_components
                for hop in interrupt.get("chain", [])))
    ]
    for component in components:
        component["regions"] = [
            region for region in component.get("regions", [])
            if region.get("relative_to") not in omitted_components
        ]
    for question in graph["open_questions"]:
        question["about"] = [
            component_id for component_id in question.get("about", [])
            if component_id not in omitted_components
        ]
    for component in components:
        ident = component.get("id")
        if isinstance(ident, str):
            component["id"] = _renamed(ident)
        component_parent = component.get("parent")
        if component_parent in component_ids:
            component["parent"] = _renamed(component_parent)
        for region in component.get("regions", []):
            relative_to = region.get("relative_to")
            if relative_to in component_ids:
                region["relative_to"] = _renamed(relative_to)
        if ident in roots:
            component["parent"] = parent

    for bus in graph["buses"]:
        ident = bus.get("id")
        if isinstance(ident, str):
            bus["id"] = _renamed(ident)
        master = bus.get("master")
        if master in component_ids:
            bus["master"] = _renamed(master)
        if "masters" in bus:
            bus["masters"] = [_renamed(item) if item in component_ids else item
                              for item in bus["masters"]]

    for connection in graph["connections"]:
        component = connection.get("component")
        bus = connection.get("bus")
        controller = connection.get("controlled_by")
        if component in component_ids:
            connection["component"] = _renamed(component)
        if bus in bus_ids:
            connection["bus"] = _renamed(bus)
        elif bus in bindings:
            connection["bus"] = bindings[bus]
        if controller in component_ids:
            connection["controlled_by"] = _renamed(controller)

    for link in graph.get("links", []):
        for endpoint in ("source", "target"):
            component_id = link[endpoint]
            if component_id in component_ids:
                link[endpoint] = _renamed(component_id)

    for cable in graph.get("xio_cables", []):
        ident = cable.get("id")
        if isinstance(ident, str):
            cable["id"] = _renamed(ident)
        cable["ends"] = [_renamed(end) for end in cable["ends"]]

    for interrupt in graph["interrupts"]:
        ident = interrupt.get("id")
        if isinstance(ident, str):
            interrupt["id"] = _renamed(ident)
        source = interrupt.get("source")
        if source in component_ids:
            interrupt["source"] = _renamed(source)
        for hop in interrupt.get("chain", []):
            at = hop.get("at")
            if at in component_ids:
                hop["at"] = _renamed(at)

    for question in graph["open_questions"]:
        ident = question.get("id")
        if isinstance(ident, str):
            question["id"] = _renamed(ident)
        question["about"] = [
            _renamed(ident) if ident in component_ids else ident
            for ident in question.get("about", [])
        ]

    return graph


def _expand_nested_module_instances(
        path: pathlib.Path, data: dict[str, Any]) -> dict[str, Any]:
    """Expand one module layer's own repeated physical unit.

    A module layer may author a unit that repeats verbatim -- an Origin 2000
    node board, say -- once, as its own small module layer, then list it
    here with only the two facts that differ per copy: `id`, which replaces
    the sub-layer's containment root everywhere (its interior still gets the
    ordinary instance prefix), and `physical_slot`, attached to that root.
    Runs at layer-load time so every later pass sees an ordinary flat graph,
    the same way the product-level `module_instances` already does.
    """
    declarations = data["module_instances"]
    if not isinstance(declarations, list) or not declarations:
        raise ResolutionError(f"module '{path}' module_instances must be a non-empty list")
    base = path.parent.resolve()
    graph: dict[str, list[Any]] = {
        field: copy.deepcopy(data.get(field, [])) for field in MODULE_GRAPH_FIELDS
    }
    for field in OPTIONAL_MODULE_GRAPH_FIELDS:
        if field in data:
            if not isinstance(data[field], list):
                raise ResolutionError(
                    f"module contract field '{field}' must be a list")
            graph[field] = copy.deepcopy(data[field])
    seen_ids: dict[str, set[str]] = {
        field: {item.get("id") for item in graph.get(field, [])
                if isinstance(item, dict) and isinstance(item.get("id"), str)}
        for field in (*MODULE_GRAPH_FIELDS, "xio_cables")
    }
    for index, declaration in enumerate(declarations):
        label = f"module '{path}' module_instances entry {index}"
        if not isinstance(declaration, dict):
            raise ResolutionError(f"{label} must be a mapping")
        unknown = sorted(set(declaration) - NESTED_MODULE_INSTANCE_FIELDS)
        if unknown:
            raise ResolutionError(f"{label} has unsupported field '{unknown[0]}'")
        reference = declaration.get("model")
        instance_id = declaration.get("id")
        parent = declaration.get("parent")
        physical_slot = declaration.get("physical_slot")
        if not all(isinstance(value, str) and value
                   for value in (reference, instance_id, parent)):
            raise ResolutionError(f"{label} requires non-empty model, id and parent")
        if not isinstance(physical_slot, dict) or not physical_slot:
            raise ResolutionError(f"{label} requires a physical_slot mapping")
        if parent not in seen_ids["components"]:
            raise ResolutionError(f"{label} names unknown enclosing parent '{parent}'")
        if instance_id in seen_ids["components"]:
            raise ResolutionError(f"{label} reuses component id '{instance_id}'")

        reference_path = pathlib.Path(reference)
        if reference_path.is_absolute():
            raise ResolutionError(f"{label} has absolute model reference '{reference}'")
        model_path = (path.parent / reference_path).resolve()
        if not model_path.is_relative_to(base):
            raise ResolutionError(
                f"{label} model '{reference}' is outside its composition directory"
            )
        if model_path == path.resolve():
            raise ResolutionError(f"recursive module-instance composition is unsupported: '{reference}'")
        if not model_path.is_file():
            raise ResolutionError(f"missing module-instance model '{model_path}'")

        sub_layer = _layer(model_path)
        if sub_layer["kind"] != "module":
            raise ResolutionError(f"module instance source '{model_path}' is not a module layer")
        contract = copy.deepcopy(sub_layer["data"])
        instance = _instantiate_module_graph(
            contract, prefix=instance_id + "-", parent=parent, module_index=index,
            omit_buses=[], observed_hardware=None, root_id=instance_id,
        )
        root = next(
            component for component in instance["components"]
            if component["id"] == instance_id
        )
        if "physical_slot" in root:
            raise ResolutionError(
                f"{label} supplies physical_slot but sub-layer '{model_path}' "
                "already authors one on its root component"
            )
        root["physical_slot"] = copy.deepcopy(physical_slot)

        for field in (*MODULE_GRAPH_FIELDS, "xio_cables"):
            if field not in instance:
                continue
            for item in instance[field]:
                ident = item.get("id") if isinstance(item, dict) else None
                if isinstance(ident, str):
                    if ident in seen_ids[field]:
                        raise ResolutionError(
                            f"{label} collides with {field[:-1]} id '{ident}'"
                        )
                    seen_ids[field].add(ident)
            graph.setdefault(field, []).extend(instance[field])
        if "links" in instance:
            graph.setdefault("links", []).extend(instance["links"])

    return graph


def _merge_module_instances(
        path: pathlib.Path, composition: dict[str, Any], resolved: dict[str, Any],
        selected: dict[str, dict[str, Any]],
        population: dict[str, Any] | None = None,
        bricks: list[str] | None = None,
        rules: tuple[str, Any] | None = None) -> list[dict[str, Any]]:
    declarations = composition.get("module_instances")
    if declarations is None:
        if rules is not None and bricks is not None:
            model_composition.validate_composition_rules(
                rules[0], rules[1], bricks)
        return []
    if not isinstance(declarations, list) or not declarations:
        raise ResolutionError("module_instances must be a non-empty list")
    base = path.parent.resolve()
    prefixes: set[str] = set()
    metadata: list[dict[str, Any]] = []
    instance_nodes = sum(
        component.get("kind") == "node-asic"
        for component in resolved.get("components", [])
        if isinstance(component, dict)
    )
    unroled: list[int] = []
    carries_router = False
    seen_ids: dict[str, set[str]] = {}
    for field in ("components", "buses", "interrupts", "open_questions",
                  "xio_cables"):
        seen_ids[field] = {
            item.get("id") for item in resolved.get(field, [])
            if isinstance(item, dict) and isinstance(item.get("id"), str)
        }

    for index, declaration in enumerate(declarations):
        label = f"module_instances entry {index}"
        if not isinstance(declaration, dict):
            raise ResolutionError(f"{label} must be a mapping")
        unknown = sorted(set(declaration) - MODULE_INSTANCE_FIELDS)
        if unknown:
            raise ResolutionError(f"{label} has unsupported field '{unknown[0]}'")
        reference = declaration.get("model")
        prefix = declaration.get("prefix")
        parent = declaration.get("parent")
        if not all(isinstance(value, str) and value
                   for value in (reference, prefix, parent)):
            raise ResolutionError(
                f"{label} requires non-empty model, prefix and parent"
            )
        if (not prefix[0].islower() or not prefix.endswith("-") or
                any(not (character.islower() or character.isdigit() or
                         character == "-") for character in prefix)):
            raise ResolutionError(
                f"{label} prefix must contain lowercase letters, digits and hyphens, "
                "and end in a hyphen"
            )
        if prefix in prefixes:
            raise ResolutionError(f"{label} reuses prefix '{prefix}'")
        prefixes.add(prefix)
        if parent not in seen_ids["components"]:
            raise ResolutionError(
                f"{label} names unknown enclosing parent '{parent}'"
            )
        reference_path = pathlib.Path(reference)
        if reference_path.is_absolute():
            raise ResolutionError(f"{label} has absolute model reference '{reference}'")
        model_path = (path.parent / reference_path).resolve()
        if not model_path.is_relative_to(base):
            raise ResolutionError(
                f"{label} model '{reference}' is outside its composition directory"
            )
        if model_path == path.resolve():
            raise ResolutionError(
                f"recursive module-instance composition is unsupported: '{reference}'"
            )
        if not model_path.is_file():
            raise ResolutionError(f"missing module-instance model '{model_path}'")

        omit_buses = declaration.get("omit_buses", [])
        observed_hardware = declaration.get("observed_hardware")
        bus_bindings = declaration.get("bus_bindings")
        adopt_roots = declaration.get("adopt_roots", False)
        if not isinstance(adopt_roots, bool):
            raise ResolutionError(f"{label} adopt_roots must be true or false")
        if (not isinstance(omit_buses, list) or
                not all(isinstance(item, str) and item for item in omit_buses)):
            raise ResolutionError(f"{label} omit_buses must be a list of bus ids")
        document = _read_yaml(model_path, "module")
        layer = _layer(model_path, document)
        if layer["kind"] != "module":
            raise ResolutionError(f"module instance source '{model_path}' is not a module layer")
        _require_layers({**selected, "module": layer})
        if bricks is not None:
            bricks.append(layer["id"])
        contract = copy.deepcopy(layer["data"])
        _attach_cpu_selection(
            contract.get("components", []), resolved.get("processors", []),
            selected["product"].get("cpu_selection"),
        )
        model_composition.validate_direct_model_references(contract)
        graph = _instantiate_module_graph(
            contract,
            prefix=prefix,
            parent=parent,
            module_index=index,
            omit_buses=omit_buses,
            observed_hardware=observed_hardware,
            bus_bindings=bus_bindings,
            adopt_roots=adopt_roots,
        )
        profiles = resolved.get("machine", {}).get("emulation", {}).get(
            "pic_profiles", {})
        if isinstance(profiles, dict):
            surviving = {item.get("id") for item in graph["components"]}
            omitted_pic_ids = {
                prefix + component["id"]
                for component in contract.get("components", [])
                if (isinstance(component, dict)
                    and component.get("kind") == "pci-host-bridge"
                    and component.get("hardware_kind") == "pic"
                    and prefix + component.get("id", "") not in surviving)
            }
            for cid in omitted_pic_ids:
                profiles.pop(cid, None)
        node_count = sum(component.get("kind") == "node-asic"
                         for component in graph["components"])
        instance_nodes += node_count
        if (population is not None and node_count and
                resolved.get("machine", {}).get("generation") != "IA64" and
                declaration.get("module_role") not in {"MASTER", "SLAVE"}):
            unroled.append(index)
        carries_router |= any(component.get("kind") == "router-asic"
                              for component in graph["components"])
        for placeholder, target in sorted((bus_bindings or {}).items()):
            if target not in {bus.get("id") for bus in resolved.get("buses", [])}:
                raise ResolutionError(
                    f"{label} binds '{placeholder}' to unknown bus '{target}'")
        if "physical_slot" in declaration:
            # A board fitted into a connector: the composition places the
            # instance root in its slot, as a nested instance does.
            physical_slot = declaration["physical_slot"]
            if not isinstance(physical_slot, dict) or not physical_slot:
                raise ResolutionError(f"{label} requires a physical_slot mapping")
            root = next(component for component in graph["components"]
                        if component.get("parent") == parent)
            if "physical_slot" in root:
                raise ResolutionError(
                    f"{label} supplies physical_slot but '{model_path}' "
                    "already authors one on its root component"
                )
            root["physical_slot"] = copy.deepcopy(physical_slot)
        fields = list(MODULE_GRAPH_FIELDS)
        fields.extend(field for field in OPTIONAL_MODULE_GRAPH_FIELDS
                      if field in graph)
        for field in fields:
            values = graph[field]
            current = resolved.setdefault(field, [])
            if not isinstance(current, list):
                raise ResolutionError(f"resolved field '{field}' must be a list")
            if field in seen_ids:
                for item in values:
                    ident = item.get("id")
                    if ident in seen_ids[field]:
                        raise ResolutionError(
                            f"{label} collides with {field[:-1]} id '{ident}'"
                        )
                    seen_ids[field].add(ident)
            current.extend(values)
        metadata.append(copy.deepcopy(declaration))
    # A routed target assigns no firmware graph roles, and a router may
    # arrive in any module instance, after the node bricks cabled to it.
    if unroled and not carries_router:
        raise ResolutionError(
            f"module instance {unroled[0]} requires module_role MASTER or SLAVE"
        )
    # A brick set the product refuses is named as such, before the node
    # count it also breaks.
    if rules is not None and bricks is not None:
        model_composition.validate_composition_rules(rules[0], rules[1], bricks)
    if population is not None and (
            population["nodes"] != instance_nodes or any(
                not isinstance(population.get(field), list) or
                len(population[field]) != instance_nodes
                for field in ("cpus_per_node", "memory_bank_mib_per_node"))):
        raise ResolutionError(
            "module instances and product population must describe the same nodes"
        )
    return metadata


def _num(value: Any) -> int:
    if isinstance(value, int):
        return value
    return int(str(value).replace("_", ""), 0)


POPULATION_MEMORY_FIELDS = {
    "dimms_per_node", "memory_mib_per_node", "memory_bank_mib_per_node",
}


def _derive_memory_kits(product: dict[str, Any], assembly: dict[str, Any]) -> None:
    """Derive a product's per-node DIMM, memory, and bank population from kits.

    A memory kit ({id, dimms, dimm_mib, banks}) on the assembly names one
    fitted DIMM population once; memory_kits_per_node names one kit per node.
    Mirrors cpu_selection: once a product uses it, the fields it derives may
    not also be hand-authored, so the two population styles never drift
    apart from each other.

    A kit's banks fill the node's locational banks starting at position 0
    unless the kit also names bank_positions (one locational bank index per
    entry in banks): a board whose fitted DIMMs land away from bank zero
    (Origin 300's 512 MiB at locational banks two and three) names them
    explicitly instead of the compiler guessing a placement no source
    states.
    """
    kit_ids = product.get("memory_kits_per_node")
    if kit_ids is None:
        return
    product_id = product["id"]
    assembly_id = assembly["id"]
    population = product.setdefault("population", {})
    if not isinstance(population, dict):
        raise ResolutionError(f"product '{product_id}' population must be a mapping")
    authored = POPULATION_MEMORY_FIELDS & set(population)
    if authored:
        raise ResolutionError(
            f"product '{product_id}' authors {sorted(authored)[0]} directly; "
            "memory_kits_per_node must supply it"
        )
    nodes = population.get("nodes")
    if (not isinstance(kit_ids, list) or not kit_ids or
            not all(isinstance(item, str) and item for item in kit_ids)):
        raise ResolutionError(
            f"product '{product_id}' memory_kits_per_node must be a list of kit ids"
        )
    if not isinstance(nodes, int) or len(kit_ids) != nodes:
        raise ResolutionError(
            f"product '{product_id}' memory_kits_per_node has {len(kit_ids)} "
            f"entries for {nodes} nodes"
        )
    capacity = assembly.get("capacity") or {}
    bank_limit = capacity.get("memory_banks_per_node")
    if not isinstance(bank_limit, int) or bank_limit < 1:
        raise ResolutionError(f"assembly '{assembly_id}' has no memory-bank capacity")
    kits = assembly.get("memory_kits")
    if not isinstance(kits, list) or not kits:
        raise ResolutionError(f"assembly '{assembly_id}' has no memory_kits")
    by_id = {
        kit["id"]: kit for kit in kits
        if isinstance(kit, dict) and isinstance(kit.get("id"), str)
    }
    dimms_per_node, memory_mib_per_node, banks_per_node = [], [], []
    for node, kit_id in enumerate(kit_ids):
        kit = by_id.get(kit_id)
        if kit is None:
            raise ResolutionError(
                f"product '{product_id}' node {node} names unknown memory kit '{kit_id}'"
            )
        dimms = kit.get("dimms")
        dimm_mib = kit.get("dimm_mib")
        banks = kit.get("banks")
        if (not isinstance(dimms, int) or not isinstance(dimm_mib, int) or
                not isinstance(banks, list) or not banks or
                not all(isinstance(size, int) and size > 0 for size in banks)):
            raise ResolutionError(f"memory kit '{kit_id}' is incomplete")
        if len(banks) > bank_limit:
            raise ResolutionError(
                f"memory kit '{kit_id}' describes more banks than "
                f"assembly '{assembly_id}' has slots for"
            )
        positions = kit.get("bank_positions")
        if positions is None:
            row = banks + [0] * (bank_limit - len(banks))
        else:
            valid = (isinstance(positions, list) and len(positions) == len(banks) and
                     all(isinstance(p, int) and 0 <= p < bank_limit for p in positions) and
                     len(set(positions)) == len(positions))
            if not valid:
                raise ResolutionError(
                    f"memory kit '{kit_id}' bank_positions must name {len(banks)} "
                    f"distinct locational banks below {bank_limit}"
                )
            row = [0] * bank_limit
            for position, size in zip(positions, banks):
                row[position] = size
        dimms_per_node.append(dimms)
        memory_mib_per_node.append(sum(banks))
        banks_per_node.append(row)
    population["dimms_per_node"] = dimms_per_node
    population["memory_mib_per_node"] = memory_mib_per_node
    population["memory_bank_mib_per_node"] = banks_per_node


def resolve_system_model(
        path: pathlib.Path, composition: dict[str, Any]) -> dict[str, Any]:
    if composition.get("configuration_version") != 1:
        raise ResolutionError(f"composition '{path}' has no supported configuration_version")
    unknown = sorted(set(composition) - {
        "configuration_version", "layers", "module_instances",
        "connector_population", "links", "xio_cables", "model_role",
        "board",
    })
    if unknown:
        raise ResolutionError(f"composition '{path}' has unsupported field '{unknown[0]}'")
    references = composition.get("layers")
    if not isinstance(references, list) or not references:
        raise ResolutionError(f"composition '{path}' has no layers")

    selected: dict[str, dict[str, Any]] = {}
    for reference in references:
        if not isinstance(reference, str) or not reference:
            raise ResolutionError(f"composition '{path}' has an invalid layer reference")
        reference_path = pathlib.Path(reference)
        if reference_path.is_absolute():
            raise ResolutionError(
                f"composition '{path}' has absolute layer reference '{reference}'"
            )
        layer_path = path.parent / reference_path
        if not layer_path.is_file():
            raise ResolutionError(f"missing layer '{layer_path}'")
        layer = _layer(layer_path)
        kind = layer["kind"]
        if kind in selected:
            raise ResolutionError(
                f"composition selects both '{selected[kind]['id']}' and "
                f"'{layer['id']}' as its {kind}"
            )
        selected[kind] = layer

    missing = sorted(REQUIRED_KINDS - selected.keys())
    if missing:
        raise ResolutionError(f"composition '{path}' is missing {', '.join(missing)} layers")
    _require_layers(selected)

    _derive_memory_kits(selected["product"], selected["assembly"])
    limits = model_composition.validate_population(selected["product"], selected["assembly"])
    resolved = _merge_data(selected)
    _attach_cpu_selection(
        resolved.get("components", []), resolved.get("processors", []),
        selected["product"].get("cpu_selection"),
    )
    _attach_processor_reset_mode(
        resolved, resolved.get("processors", []),
        selected["product"].get("cpu_selection"),
    )
    _attach_processor_options(
        resolved, resolved.get("processors", []),
        selected["product"].get("cpu_selection"),
    )
    graphics = selected["product"].get("graphics")
    if graphics is not None:
        resolved.setdefault("machine", {})["graphics"] = (
            model_graphics.resolve_graphics(
                selected["product"]["id"], graphics,
                model_graphics.load_graphics_products(path.parent)))
    # A composition may keep a product's emulation target as a reference
    # of its own: another brick set on the same product rules, which the
    # emulator does not build. It carries no emulation choices then.
    if "model_role" in composition:
        if composition["model_role"] != "reference":
            raise ResolutionError(
                f"composition '{path}' may set model_role reference only")
        resolved.setdefault("machine", {})["model_role"] = "reference"
        resolved["machine"].pop("emulation", None)
        resolved["machine"].pop("harness", None)
    machine = resolved.get("machine", {})
    routed = model_composition.reject_routed_firmware_graphs(resolved)
    population = selected["product"]["population"]
    check_population = machine.get("model_role") == "emulation-target" and not routed
    bricks = [selected["module"]["id"]] if "module" in selected else []
    rules = selected["product"].get("composition_rules")
    module_instances = _merge_module_instances(
        path, composition, resolved, selected,
        population if check_population else None, bricks,
        None if rules is None else (selected["product"]["id"], rules))
    model_composition.validate_supported_processors(
        selected["product"]["id"], selected["product"].get("topology", {}),
        resolved.get("components", []))
    if "links" in composition:
        if not isinstance(composition["links"], list):
            raise ResolutionError("configuration links must be a list")
        resolved.setdefault("links", []).extend(
            copy.deepcopy(composition["links"]))
    # A cable to a brick the product layer does not place, such as a second
    # I/O brick, belongs to the composition that places it.
    if "xio_cables" in composition:
        if not isinstance(composition["xio_cables"], list):
            raise ResolutionError("configuration xio_cables must be a list")
        resolved.setdefault("xio_cables", []).extend(
            copy.deepcopy(composition["xio_cables"]))
    routed = routed or (
        machine.get("model_role") == "emulation-target" and
        model_composition._fabric_topology(resolved) == "router")
    if routed and any("module_role" in item for item in module_instances):
        raise ResolutionError("routed target must not assign firmware graph module roles")
    exclusions = model_composition.component_exclusions([
        (f"{layer['kind']} '{layer['id']}'", layer.get("excluded_components"))
        for layer in selected.values()
    ], resolved.get("components"))
    if "excluded_components" in resolved:
        raise ResolutionError(
            "excluded_components must be declared on a layer, not inside layer data"
        )
    if exclusions:
        resolved["excluded_components"] = exclusions
    if resolved.get("model_version") != 1:
        raise ResolutionError(f"composition '{path}' does not resolve a model_version")

    product = selected["product"]
    resolved["composition"] = {
        "architecture": selected["architecture"]["id"],
        "platform": selected["assembly"]["platform"],
        "assembly": selected["assembly"]["id"],
        "product": product["id"],
        "layers": [{"kind": kind, "id": layer["id"]} for kind, layer in selected.items()],
        "topology": copy.deepcopy(product["topology"]),
        "population": copy.deepcopy(product["population"]),
        "limits": limits,
    }
    if "connector_population" in composition:
        resolved["composition"]["connector_population"] = copy.deepcopy(
            composition["connector_population"]
        )
    if module_instances:
        resolved["composition"]["module_instances"] = module_instances
    if "board" in composition:
        board = composition["board"]
        if not isinstance(board, str) or not _BOARD.match(board):
            raise ResolutionError(
                f"composition '{path}' names invalid board '{board}'")
        resolved["composition"]["board"] = board
    return resolved


def _validate_resolved_system_model(model: dict[str, Any]) -> dict[str, Any]:
    """Validate an already-resolved model dictionary."""
    return model_composition.check_composition(model)


_IDENTIFIER = re.compile(r"^[a-z][a-z0-9-]*$")
# A board= value: the board's IP number, lower-cased.
_BOARD = re.compile(r"^ip[0-9]+$")


def _resolve_variants(
        path: pathlib.Path, document: dict[str, Any]) -> list[dict[str, Any]]:
    """Resolve a composition, once per variant when it declares some.

    A product sold with more than one board for the same machine (the
    Tezro's one-processor and two/four-processor interface boards, the
    IP53 and IP59 node boards) is one composition whose `variants` each
    add their own layers to the shared ones. Every variant resolves to a
    complete model of its own and compiles to its own topology record,
    which takes the variant's `name`: topology names are unique in the
    catalogue, so the name alone selects the record and its board.
    Exactly one variant is the default: the one a caller that names no
    variant gets, and the one the machine describes itself from.

    A composition whose topology takes more than one node board (the
    IP53 and its 1 GHz successor, the IP59) names the board each variant
    builds in `board`. Either every model of a composition names a board
    or none does; one that names none builds the board its board layer
    describes.
    """
    variants = document.get("variants")
    if variants is None:
        return [resolve_system_model(path, document)]
    label = f"composition '{path}'"
    if not _IDENTIFIER.match(path.stem):
        raise ResolutionError(
            f"{label} declares variants, so its file name must be a "
            "topology identifier")
    if not isinstance(variants, list) or len(variants) < 2:
        raise ResolutionError(f"{label} variants must list at least two")
    shared = document.get("layers", [])
    if not isinstance(shared, list):
        raise ResolutionError(f"{label} has an invalid layer list")
    models = []
    seen: set[str] = set()
    names: set[str] = set()
    for variant in variants:
        if not isinstance(variant, dict):
            raise ResolutionError(
                f"{label} has a variant that is not a mapping")
        unknown = sorted(set(variant) - {
            "id", "name", "default", "layers", "board", "module_instances"})
        if unknown:
            raise ResolutionError(
                f"{label} variant has unsupported field '{unknown[0]}'")
        ident = variant.get("id")
        if not isinstance(ident, str) or not _IDENTIFIER.match(ident):
            raise ResolutionError(f"{label} has a variant with an invalid id")
        if ident in seen:
            raise ResolutionError(f"{label} lists variant '{ident}' twice")
        seen.add(ident)
        name = variant.get("name")
        if not isinstance(name, str) or not _IDENTIFIER.match(name):
            raise ResolutionError(
                f"{label} variant '{ident}' needs a topology name")
        if name in names:
            raise ResolutionError(f"{label} names topology '{name}' twice")
        names.add(name)
        default = variant.get("default", False)
        if not isinstance(default, bool):
            raise ResolutionError(
                f"{label} variant '{ident}' default must be a boolean")
        layers = variant.get("layers")
        if not isinstance(layers, list) or not layers:
            raise ResolutionError(f"{label} variant '{ident}' has no layers")
        composition = {key: copy.deepcopy(value)
                       for key, value in document.items() if key != "variants"}
        composition["layers"] = list(shared) + list(layers)
        if "board" in variant:
            composition["board"] = variant["board"]
        # A variant may place its own modules, as the Origin 3900's IP59
        # Cx-brick does in place of the IP53 one.
        if "module_instances" in variant:
            composition["module_instances"] = copy.deepcopy(
                variant["module_instances"])
        model = resolve_system_model(path, composition)
        model["composition"]["product"] = name
        model["composition"]["variant"] = {"id": ident, "default": default}
        models.append(model)
    if sum(model["composition"]["variant"]["default"] for model in models) != 1:
        raise ResolutionError(f"{label} must mark exactly one variant default")
    declared = {"board" in model["composition"] for model in models}
    if declared == {True, False}:
        raise ResolutionError(
            f"{label} names a board for some variants but not all")
    return models


def _load_system_models(model_path: pathlib.Path) -> list[dict[str, Any]]:
    document = _read_yaml(model_path, "model")
    if "configuration_version" not in document:
        raise ResolutionError("system model input must be a layered composition")
    return [_validate_resolved_system_model(model)
            for model in _resolve_variants(model_path, document)]


def load_system_models(path: str | pathlib.Path) -> list[dict[str, Any]]:
    """Resolve and validate every variant of a layered composition, or its
    one model when it declares no variants."""
    return _load_system_models(pathlib.Path(path).resolve())


def model_variant(model: dict[str, Any]) -> str | None:
    """The board variant a resolved model is, or None for a composition
    that declares no variants."""
    variant = model.get("composition", {}).get("variant")
    return None if variant is None else variant["id"]


def declared_board(model: dict[str, Any]) -> str | None:
    """The board a resolved model's composition names, or None for one that
    leaves it to the board layer."""
    return model.get("composition", {}).get("board")


def is_default_variant(model: dict[str, Any]) -> bool:
    """Whether a resolved model is its composition's default: always, for
    a composition that declares no variants."""
    variant = model.get("composition", {}).get("variant")
    return variant is None or variant["default"]


def load_system_model(path: str | pathlib.Path,
                      variant: str | None = None) -> dict[str, Any]:
    """Resolve and validate a layered system-model composition: the named
    board variant, or the default one when @variant is None."""
    for model in load_system_models(path):
        if (is_default_variant(model) if variant is None
                else model_variant(model) == variant):
            return model
    raise ResolutionError(f"composition '{path}' has no variant '{variant}'")
