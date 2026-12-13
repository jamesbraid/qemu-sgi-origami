# SPDX-License-Identifier: BSD-3-Clause

"""Shared YAML loading, JSON-tree copying, and schema-validator caching."""

from __future__ import annotations

import copy
import functools
import hashlib
import json
import os
import pathlib
from typing import Any

import yaml

# Prefer libyaml when available; the Python SafeLoader is ~10x slower.
_YAML_LOADER = getattr(yaml, "CSafeLoader", yaml.SafeLoader)
_SCALARS = (str, int, float, bool, type(None))
_SCHEMA_RESULTS: dict[str, list[str]] = {}


def copy_data(value: Any) -> Any:
    """Deep-copy plain YAML/JSON containers without copy.deepcopy overhead."""
    t = type(value)
    if t is dict:
        return {k: copy_data(v) for k, v in value.items()}
    if t is list:
        return [copy_data(item) for item in value]
    if t in _SCALARS:
        return value
    return copy.deepcopy(value)


@functools.lru_cache(maxsize=512)
def _parse_yaml_cached(text: str) -> Any:
    return yaml.load(text, Loader=_YAML_LOADER)


def load_yaml(text: str) -> Any:
    """Parse YAML text with the C loader when present, returning a fresh copy."""
    return copy_data(_parse_yaml_cached(text))


@functools.lru_cache(maxsize=16)
def _validator_from_json(schema_json: str) -> Any:
    import jsonschema
    return jsonschema.Draft202012Validator(json.loads(schema_json))


def schema_validator(schema: dict[str, Any]) -> Any:
    """Return a cached Draft202012Validator for @schema."""
    key = json.dumps(schema, sort_keys=True, separators=(",", ":"))
    return _validator_from_json(key)


def _run_schema_check(validator: Any, model: dict[str, Any]) -> list[str]:
    problems: list[str] = []
    for error in sorted(validator.iter_errors(model), key=lambda e: list(e.path)):
        where = "/".join(str(p) for p in error.path) or "(document root)"
        problems.append(f"schema: {where}: {error.message}")
    return problems


def read_disk_cache(namespace: str, key: str) -> Any | None:
    """Return cached JSON value for (@namespace, @key), or None on miss."""
    cache_dir = os.environ.get("SGI_MODEL_CACHE_DIR")
    if not cache_dir:
        return None
    cache_path = pathlib.Path(cache_dir) / f"{namespace}-{key}.json"
    try:
        return json.loads(cache_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def write_disk_cache(namespace: str, key: str, value: Any) -> None:
    """Write @value atomically under SGI_MODEL_CACHE_DIR when configured."""
    cache_dir = os.environ.get("SGI_MODEL_CACHE_DIR")
    if not cache_dir:
        return
    cache_path = pathlib.Path(cache_dir) / f"{namespace}-{key}.json"
    try:
        cache_path.parent.mkdir(parents=True, exist_ok=True)
    except OSError:
        return
    tmp = cache_path.with_name(f".{namespace}-{key}.{os.getpid()}.tmp")
    try:
        tmp.write_text(json.dumps(value, separators=(",", ":")),
                       encoding="utf-8")
        os.replace(tmp, cache_path)
    except OSError:
        tmp.unlink(missing_ok=True)


def input_tree_digest(model_root: pathlib.Path, *,
                      paths: tuple[pathlib.Path, ...] = (),
                      extra: Any = None) -> str:
    """SHA-256 over @model_root, sgi_model sources, @paths, and @extra."""
    h = hashlib.sha256()
    root = pathlib.Path(model_root).resolve()
    pkg_dir = pathlib.Path(__file__).resolve().parent
    for py_path in sorted(pkg_dir.glob("*.py")):
        h.update(b"P\0")
        h.update(py_path.name.encode("utf-8"))
        h.update(b"\0")
        h.update(py_path.read_bytes())
    if root.is_dir():
        for entry in sorted(p for p in root.rglob("*") if p.is_file()):
            h.update(b"M\0")
            h.update(entry.relative_to(root).as_posix().encode("utf-8"))
            h.update(b"\0")
            h.update(entry.read_bytes())
    for raw_path in paths:
        p = pathlib.Path(raw_path).resolve()
        h.update(b"I\0")
        try:
            rel = p.relative_to(root).as_posix()
            h.update(rel.encode("utf-8"))
        except ValueError:
            h.update(str(p).encode("utf-8"))
            h.update(b"\0")
            if p.is_file():
                h.update(p.read_bytes())
    if extra is not None:
        h.update(b"E\0")
        h.update(json.dumps(extra, sort_keys=True,
                            separators=(",", ":")).encode("utf-8"))
    return h.hexdigest()


def check_schema_cached(model: dict[str, Any], schema: dict[str, Any]) -> list[str]:
    """Validate @model against @schema, caching by canonical JSON digest."""
    try:
        schema_json = json.dumps(schema, sort_keys=True, separators=(",", ":"))
        model_json = json.dumps(model, sort_keys=True, separators=(",", ":"))
    except TypeError:
        return _run_schema_check(schema_validator(schema), model)

    digest = hashlib.sha256(
        (schema_json + "\0" + model_json).encode("utf-8")
    ).hexdigest()
    cached = _SCHEMA_RESULTS.get(digest)
    if cached is not None:
        return list(cached)

    cache_dir = os.environ.get("SGI_MODEL_CACHE_DIR")
    cache_path = (pathlib.Path(cache_dir) / f"{digest}.json"
                  if cache_dir else None)
    if cache_path is not None:
        try:
            problems = json.loads(cache_path.read_text(encoding="utf-8"))
            if isinstance(problems, list):
                _SCHEMA_RESULTS[digest] = problems
                return list(problems)
        except (OSError, ValueError):
            pass

    problems = _run_schema_check(_validator_from_json(schema_json), model)
    _SCHEMA_RESULTS[digest] = problems
    if cache_path is not None:
        tmp = cache_path.with_name(f".{digest}.{os.getpid()}.tmp")
        try:
            tmp.write_text(json.dumps(problems), encoding="utf-8")
            os.replace(tmp, cache_path)
        except OSError:
            tmp.unlink(missing_ok=True)
    return list(problems)
