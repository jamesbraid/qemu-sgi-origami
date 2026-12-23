#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Generate hw/mips/sgi/catalogue from the SGI machine models."""

import argparse
import pathlib
import sys

from sgi_model.model_qemu import generate_qemu_inputs

ROOT = pathlib.Path(__file__).resolve().parents[1]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inputs", type=pathlib.Path,
                        default=ROOT / "hw/mips/sgi/models",
                        help="model-input directory (default: %(default)s)")
    parser.add_argument("--output", type=pathlib.Path, default=ROOT,
                        help="tree to write to (default: this one)")
    args = parser.parse_args()
    try:
        outputs = generate_qemu_inputs(args.inputs, args.output)
    except (OSError, ValueError) as error:
        print(f"sgi-model: {error}", file=sys.stderr)
        return 1
    for output in outputs:
        print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
