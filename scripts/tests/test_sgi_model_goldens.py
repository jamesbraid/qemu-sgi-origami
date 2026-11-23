# SPDX-License-Identifier: BSD-3-Clause

#!/usr/bin/env python3
"""Golden captures for resolved machine configurations.

Each configuration has a directory under system-model-fixtures with its
resolved descriptor as canonical JSON and its SHA-256. This checks resolver
output independently of the compiler. The format-2 compiler has separate
goldens under system-model-fixtures/format2/<configuration>/.
ORIGAMI_UPDATE_GOLDENS=1 recaptures these files.
"""

from __future__ import annotations

import difflib
import hashlib
import json
import os
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
INPUTS = ROOT / "hw/mips/sgi/models"
FIXTURES = pathlib.Path(__file__).resolve().parent / "system-model-fixtures"

sys.path.insert(0, str(ROOT / "scripts"))

from sgi_model.model_validation import load_checked_system_model, schema


# Configuration name -> model input filename.
CONFIGURATIONS = {
    "origin200": "origin200.yaml",
    "origin200-dual": "origin200-dual.yaml",
    "origin200-gigachannel": "origin200-gigachannel.yaml",
    "origin200-gigachannel-loopback": "origin200-gigachannel-loopback.yaml",
    "origin2000": "origin2000.yaml",
    "origin2000-rack": "origin2000-rack.yaml",
    "origin2000-deskside": "origin2000-deskside.yaml",
    "origin300": "origin300.yaml",
    "origin300-two-chassis": "origin300-two-chassis.yaml",
    "origin3200": "origin3200.yaml",
    "origin3200-two-ibricks": "origin3200-two-ibricks.yaml",
    "origin3200-xbrick": "origin3200-xbrick.yaml",
    "origin3200-with-pbrick": "origin3200-with-pbrick.yaml",
    "origin3200-with-pxbrick": "origin3200-with-pxbrick.yaml",
    "origin3200-with-ixbrick": "origin3200-with-ixbrick.yaml",
    "origin3900": "origin3900.yaml",
    "origin3900-memory-node": "origin3900-memory-node.yaml",
    "origin3900-with-ixbrick": "origin3900-with-ixbrick.yaml",
    "origin3900-4cx": "origin3900-4cx.yaml",
    "origin3900-6cx": "origin3900-6cx.yaml",
    "origin3900-8cx": "origin3900-8cx.yaml",
    "origin3900-12cx": "origin3900-12cx.yaml",
    "origin3900-16cx": "origin3900-16cx.yaml",
    "origin3900-32cx": "origin3900-32cx.yaml",
    "origin3400": "origin3400.yaml",
    "origin3400-two-routers": "origin3400-two-routers.yaml",
    "origin3800": "origin3800.yaml",
    "origin3800-high-bandwidth": "origin3800-high-bandwidth.yaml",
    "origin3800-64p": "origin3800-64p.yaml",
    "origin3800-128p": "origin3800-128p.yaml",
    "origin3800-256p": "origin3800-256p.yaml",
    "origin3800-288p": "origin3800-288p.yaml",
    "origin3800-320p": "origin3800-320p.yaml",
    "origin3800-352p": "origin3800-352p.yaml",
    "origin3800-384p": "origin3800-384p.yaml",
    "origin3800-416p": "origin3800-416p.yaml",
    "origin3800-448p": "origin3800-448p.yaml",
    "origin3800-480p": "origin3800-480p.yaml",
    "origin3800-512p": "origin3800-512p.yaml",
    "origin3400-two-partitions": "origin3400-two-partitions.yaml",
    "onyx2-rack": "onyx2-rack.yaml",
    "onyx2-deskside": "onyx2-deskside.yaml",
    "onyx3000": "onyx3000.yaml",
    "onyx3400": "onyx3400.yaml",
}


def canonical_descriptor(model: dict) -> str:
    return json.dumps(model, sort_keys=True, indent=2) + "\n"


def captured_files(configuration: str) -> dict[str, str]:
    """Every golden file this configuration's directory should hold."""
    model = load_checked_system_model(INPUTS / CONFIGURATIONS[configuration], model_schema=schema(INPUTS))
    descriptor = canonical_descriptor(model)
    digest = hashlib.sha256(descriptor.encode()).hexdigest() + "\n"
    return {"resolved.json": descriptor, "resolved.sha256": digest}


class GoldenTests(unittest.TestCase):
    def test_every_configuration_matches_its_golden_directory(self):
        update = os.environ.get("ORIGAMI_UPDATE_GOLDENS") == "1"
        for configuration in CONFIGURATIONS:
            with self.subTest(configuration=configuration):
                directory = FIXTURES / configuration
                expected = captured_files(configuration)
                if update:
                    directory.mkdir(parents=True, exist_ok=True)
                    for stale in directory.iterdir():
                        if stale.name not in expected:
                            stale.unlink()
                    for name, text in expected.items():
                        (directory / name).write_text(text)
                    continue
                self.assertTrue(
                    directory.is_dir(),
                    f"missing golden directory {directory}; "
                    "run with ORIGAMI_UPDATE_GOLDENS=1 to capture it",
                )
                existing = {path.name for path in directory.iterdir()}
                extra = sorted(existing - set(expected))
                self.assertEqual(
                    extra, [],
                    f"{directory} has golden files no longer produced: {extra}",
                )
                for name, text in expected.items():
                    with self.subTest(file=name):
                        golden = directory / name
                        self.assertTrue(
                            golden.exists(),
                            f"missing golden file {golden}; "
                            "run with ORIGAMI_UPDATE_GOLDENS=1 to capture it",
                        )
                        actual = golden.read_text()
                        if actual != text:
                            diff = "".join(difflib.unified_diff(
                                actual.splitlines(keepends=True),
                                text.splitlines(keepends=True),
                                fromfile=str(golden),
                                tofile=f"{golden} (regenerated)",
                            ))
                            self.fail(f"{golden} differs from the resolved model:\n{diff}")


if __name__ == "__main__":
    unittest.main()
