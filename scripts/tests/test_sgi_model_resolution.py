# SPDX-License-Identifier: BSD-3-Clause

"""Tests for public system-model resolution and compilation."""

import functools
import os
import pathlib
import sys
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
INPUTS = ROOT / "hw/mips/sgi/models"
sys.path.insert(0, str(ROOT / "scripts"))

from sgi_model.model_compile import CompileError, compile_model
from sgi_model.model_validation import discover_model_paths, load_checked_system_models
from sgi_model.registry import (
    IMPLEMENTED_COMPOSITIONS, IMPLEMENTED_TOPOLOGIES, REFERENCE_TOPOLOGIES,
)


@functools.cache
def _checked():
    return load_checked_system_models(
        discover_model_paths(INPUTS), model_root=INPUTS)


class ResolutionTests(unittest.TestCase):
    def test_every_implemented_input_resolves_and_compiles(self):
        checked = _checked()
        compiled = {
            compile_model(model)["name"]: model
            for path, model in checked
            if path.stem in IMPLEMENTED_COMPOSITIONS
        }
        self.assertEqual(set(compiled), set(IMPLEMENTED_TOPOLOGIES))
        # Both sets come from the registry, so pin the Altix ones by hand.
        self.assertEqual([n for n in sorted(compiled) if n.startswith("altix")],
                         ["altix330", "altix3300", "altix350",
                          "altix350-dual-plane", "altix350-ring",
                          "altix350-single-plane"])
        for name, model in compiled.items():
            self.assertEqual(model["machine"]["model_role"], "emulation-target")
            self.assertEqual(model["machine"]["emulation"]["lifecycle"], "implemented")
            self.assertTrue(model["components"])

    def test_chimera_reference_offerings_resolve_but_do_not_export(self):
        checked = _checked()
        references = {
            path.stem: model for path, model in checked
            if path.stem in REFERENCE_TOPOLOGIES
        }
        self.assertEqual(set(references), set(REFERENCE_TOPOLOGIES))
        self.assertFalse(set(REFERENCE_TOPOLOGIES) & set(IMPLEMENTED_TOPOLOGIES))
        for name, model in references.items():
            with self.subTest(topology=name):
                self.assertEqual(model["machine"]["model_role"], "reference")
                with self.assertRaisesRegex(CompileError, "model_role 'reference'"):
                    compile_model(model)

    def test_uncached_resolution_matches_cache(self):
        with mock.patch.dict(os.environ, {"SGI_MODEL_CACHE_DIR": ""}):
            uncached = load_checked_system_models(
                discover_model_paths(INPUTS), model_root=INPUTS)
        self.assertEqual(uncached, _checked())


if __name__ == "__main__":
    unittest.main()
